/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Y700AuxBatt.sys (v1.0.0.17) - Native Windows 11 ARM64 Battery, Fast-Charger
 * & Dual USB-C UCSI/GPIO29 Auto-Mux Driver for Lenovo Legion Y700 Gen 4
 * (TB322FU / elden, SM8750, AuxiliaryOS).
 *
 * Verified directly against Lenovo TB322FU signed adsp.mbn (charger_pd):
 *   - Owner 32778 (0x800A) on GLink channel "PMIC_RTR_ADSP_APPS" ("SMEM"/"lpass"):
 *       0x30 / 0x31 = Qualcomm BAT_GET / BAT_SET
 *       0x32 / 0x33 = Qualcomm USB_GET / USB_SET
 *       0x60 / 0x61 = Lenovo / Huaqin HQ_GET / HQ_SET
 *   - Owner 32779 (0x800B) = UCSI 1.x PPM (0x11 READ, 0x12 WRITE, 0x13 NOTIFY)
 *       Monitors both C1 (long edge, connector 1) and C2 (short edge, connector 2)
 *       and drives TLMM GPIO 29 (0x0F11D000: LOW = C1, HIGH = C2) matching stock
 *       Lenovo ucsi_qti_glink.ko priority (pure PD/PPS chargers never steal the
 *       shared DWC3 data mux from peripherals on the other port).
 *   - Owner 32780 (0x800C) = USBC_PAN / AltMode (0x15 enable/ack, 0x16 notify)
 *   - BAT_SET 24/25/26 on TB322FU are Qualcomm battmngr_set_charging_limit
 *     (enable, start_soc, target_soc) - NOT OnePlus BATT_CHG_EN!
 *   - HQ_SET 27 = INPUT_SUSPEND (0 = active, 1 = suspend)
 *   - HQ_SET 28 = CHARGING_ENABLE (1 = charge & bypass_chg_en=0, 0 = bypass_chg_en=1)
 *   - HQ_GET 27/28 fall through to the default case and return the cached HQ_SET
 *     value (ctx+0x784+prop*4), so HQ_GET 27 == current INPUT_SUSPEND state.
 *   - HQ_GET 50 is (votable@0x602e2298 == 0), NOT "input active"; HQ_GET 38 is an
 *     ADC/limit read (channel 3, ~4480 = FV), NOT the side USB-C2 VBUS.
 *   - Lenovo ADSP [LENOVO_ICM_CP] autonomously drives 68W PPS + dual Southchip SC8541
 *     charge pumps + PMIH010x buck + dual Mitsumi MM8013 fuel gauges when unrestricted.
 */
#include <ntddk.h>
#define WDF_TYPE_DEFAULT_SECTION_NAME ".wdfctx"
#include <wdf.h>
#include <wmistr.h>
#include <wmilib.h>
#include <batclass.h>
#include <stddef.h>
#include "Y700AuxBatt.h"

#ifndef PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES
#define PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES 0x00000001
#endif

/* GUID_DEVINTERFACE_GLINK = {f9d15453-8335-434c-aa72-fcd925f135f3} */
static const GUID kGuidDevInterfaceGlink =
    { 0xf9d15453, 0x8335, 0x434c, { 0xaa, 0x72, 0xfc, 0xd9, 0x25, 0xf1, 0x35, 0xf3 } };

/* GUID_GLINK_API_INTERFACE = {dc424aec-4d0f-4a41-8ea6-b33f4ccadf28} */
static const GUID kGuidGlinkApiInterface =
    { 0xdc424aec, 0x4d0f, 0x4a41, { 0x8e, 0xa6, 0xb3, 0x3f, 0x4c, 0xca, 0xdf, 0x28 } };

/* GUID_DEVICE_INTERFACE_ARRIVAL = {cb3a4004-46f0-11d0-b08f-00609713053f} */
static const GUID kGuidDevInterfaceArrival =
    { 0xcb3a4004, 0x46f0, 0x11d0, { 0xb0, 0x8f, 0x00, 0x60, 0x97, 0x13, 0x05, 0x3f } };

/* GUID_DEVICE_INTERFACE_REMOVAL = {cb3a4005-46f0-11d0-b08f-00609713053f} */
static const GUID kGuidDevInterfaceRemoval =
    { 0xcb3a4005, 0x46f0, 0x11d0, { 0xb0, 0x8f, 0x00, 0x60, 0x97, 0x13, 0x05, 0x3f } };

static const GUID kGuidDiagInterface = Y700_AUXBATT_DIAG_GUID;

/* Qualcomm Adreno qcdxkm8750.sys Type-C DisplayPort HPD Kernel Interface
 * {86261F2E-B53A-4A26-8F26-327900331CF8} */
static const GUID kGuidQcdxDpHpd =
    { 0x86261f2e, 0xb53a, 0x4a26, { 0x8f, 0x26, 0x32, 0x79, 0x00, 0x33, 0x1c, 0xf8 } };

typedef NTSTATUS (*PFN_QCDX_HPD_EVENT)(PVOID ctx, ULONG port, ULONG code);
typedef NTSTATUS (*PFN_QCDX_HPD_IRQ)(PVOID ctx, ULONG port, ULONG irq);

/* ---- Qualcomm Windows qcglink8750.sys Kernel Interface (0xC0, v1) ---- */
typedef void *glink_handle_type;
typedef void *glink_link_handle_type;

typedef struct {
    const char *xport;
    const char *remote_ss;
    uint32_t    link_state; /* 0 = UP, 1 = DOWN */
    uint32_t    _pad;
} glink_link_info_type;

typedef void (*glink_link_state_notif_cb)(const glink_link_info_type *link_info, void *priv);

typedef struct {
    uint32_t                  version;       /* +0x00 = 1 */
    uint32_t                  _pad0;         /* +0x04 = 0 */
    const char               *xport;         /* +0x08 = "SMEM" */
    const char               *remote_ss;     /* +0x10 = "lpass" */
    glink_link_state_notif_cb link_notifier; /* +0x18 */
    glink_link_handle_type    handle;        /* +0x20 (OUT) */
} glink_link_id_type;

_Static_assert(sizeof(glink_link_id_type) == 0x28, "glink_link_id_type size");

typedef void (*glink_rx_notification_cb)(
    glink_handle_type handle,
    const void *priv,
    const void *pkt_priv,
    const void *ptr,
    size_t size,
    size_t intent_used);

typedef void (*glink_tx_notification_cb)(
    glink_handle_type handle,
    const void *priv,
    const void *pkt_priv,
    const void *ptr,
    size_t size);

typedef void (*glink_state_notification_cb)(
    glink_handle_type handle,
    const void *priv,
    uint32_t event); /* 0 = CONNECTED, 1 = LOCAL_DISCONNECTED, 2 = REMOTE_DISCONNECTED */

typedef BOOLEAN (*glink_notify_rx_intent_req_cb)(
    glink_handle_type handle,
    const void *priv,
    size_t req_size);

typedef void (*glink_notify_rx_intent_cb)(
    glink_handle_type handle,
    const void *priv,
    size_t size);

typedef void (*glink_notify_rx_sigs_cb)(
    glink_handle_type handle,
    const void *priv,
    uint32_t prev,
    uint32_t curr);

typedef void (*glink_notify_abort_cb)(
    glink_handle_type handle,
    const void *priv,
    const void *pkt_priv);

typedef struct {
    const char                   *transport;            /* +0x00 */
    const char                   *remote_ss;            /* +0x08 */
    const char                   *name;                 /* +0x10 */
    uint32_t                      options;              /* +0x18 */
    uint32_t                      _pad0;                /* +0x1C */
    const void                   *priv;                 /* +0x20 */
    glink_rx_notification_cb      notify_rx;            /* +0x28 */
    void                         *notify_rxv;           /* +0x30 */
    void                         *notify_rx_tracer_pkt; /* +0x38 */
    glink_tx_notification_cb      notify_tx_done;       /* +0x40 */
    glink_state_notification_cb   notify_state;         /* +0x48 */
    glink_notify_rx_intent_req_cb notify_rx_intent_req; /* +0x50 */
    glink_notify_rx_intent_cb     notify_rx_intent;     /* +0x58 */
    glink_notify_rx_sigs_cb       notify_rx_sigs;       /* +0x60 */
    glink_notify_abort_cb         notify_rx_abort;      /* +0x68 */
    glink_notify_abort_cb         notify_tx_abort;      /* +0x70 */
    uint64_t                      _reserved[2];         /* +0x78..+0x87 */
} glink_open_config_type;

_Static_assert(offsetof(glink_open_config_type, notify_tx_done) == 0x40, "notify_tx_done offset");
_Static_assert(offsetof(glink_open_config_type, notify_state) == 0x48, "notify_state offset");
_Static_assert(sizeof(glink_open_config_type) == 0x88, "glink_open_config_type size");

typedef struct {
    INTERFACE InterfaceHeader;                                                                /* +0x00..+0x1F */
    int (*GLinkRegisterLinkStateCb)(glink_link_id_type *link_id, void *priv);                 /* +0x20 */
    int (*GLinkDeregisterLinkStateCb)(glink_link_handle_type handle);                         /* +0x28 */
    int (*GLinkOpen)(const glink_open_config_type *cfg, glink_handle_type *handle);           /* +0x30 */
    int (*GLinkClose)(glink_handle_type handle);                                              /* +0x38 */
    int (*GLinkTx)(glink_handle_type handle, const void *pkt_priv, const void *data, size_t size, uint32_t options); /* +0x40 */
    void *GLinkTxV;                                                                           /* +0x48 */
    int (*GLinkQueueRxIntent)(glink_handle_type handle, const void *pkt_priv, size_t size);   /* +0x50 */
    int (*GLinkRxDone)(glink_handle_type handle, const void *ptr, BOOLEAN reuse);             /* +0x58 */
    void *Reserved[12];                                                                       /* +0x60..+0xBF */
} GLINK_API_INTERFACE;

_Static_assert(offsetof(GLINK_API_INTERFACE, GLinkRegisterLinkStateCb) == 0x20, "reg offset");
_Static_assert(offsetof(GLINK_API_INTERFACE, GLinkOpen) == 0x30, "open offset");
_Static_assert(offsetof(GLINK_API_INTERFACE, GLinkTx) == 0x40, "tx offset");
_Static_assert(offsetof(GLINK_API_INTERFACE, GLinkQueueRxIntent) == 0x50, "rxintent offset");
_Static_assert(offsetof(GLINK_API_INTERFACE, GLinkRxDone) == 0x58, "rxdone offset");
_Static_assert(sizeof(GLINK_API_INTERFACE) == 0xC0, "GLINK_API_INTERFACE size");

#define GLINK_TX_REQ_INTENT 1u

/* ---- PMIC_RTR_ADSP_APPS Battery Manager Protocol (Owner 32778 = 0x800A) ---- */
#define PBM_OWNER           32778u
#define PBM_TYPE_REQUEST    1u
#define PBM_TYPE_NOTIFY     2u
#define PBM_OP_SET_NOTIFY   0x04u
#define PBM_OP_NOTIFY       0x07u
#define PBM_OP_BAT_GET      0x30u
#define PBM_OP_BAT_SET      0x31u
#define PBM_OP_USB_GET      0x32u
#define PBM_OP_USB_SET      0x33u
#define PBM_OP_HQ_GET       0x60u
#define PBM_OP_HQ_SET       0x61u

/* UCSI (Owner 0x800B) & USBC_PAN (Owner 0x800C) on the same PMIC_RTR_ADSP_APPS channel */
#define UCSI_OWNER          0x800Bu
#define UCSI_OP_READ        0x11u
#define UCSI_OP_WRITE       0x12u
#define UCSI_OP_NOTIFY      0x13u
#define PAN_OWNER           0x800Cu
#define PAN_OP_REQ          0x15u
#define PAN_OP_NOTIFY       0x16u

/* Lenovo TB322FU Dual USB-C Data Mux: TLMM GPIO 29 (0x0F100000 + 29 * 0x1000)
 * LOW (0) = C1 (long edge, connector 1); HIGH (1) = C2 (short edge, connector 2) */
#define Y700_TLMM_GPIO29_PA 0x0F11D000ULL
/* Lenovo TB322FU C1 (Long Edge) DP AUX Switch FSA4480 @ I2C 0x43 & Shared NXP PTN3222 eUSB2 Repeater @ I2C 0x4F
 * on qupv3_se5 (TLMM GPIO 52 SDA / 53 SCL) */
#define Y700_TLMM_GPIO52_PA   0x0F134000ULL
#define Y700_TLMM_GPIO53_PA   0x0F135000ULL
#define Y700_FSA4480_SUB_ADDR 0x42u
#define Y700_FSA4480_ADDR     0x43u
#define Y700_PTN3222_ADDR     0x4Fu
/* SM8750 USB3/DP QMP Combo PHY, M31 eUSB2 HS PHY, TCSR RefClk, GCC USB Clocks, DWC3 Core & QSCRATCH */
#define Y700_GCC_QUSB2_PA   0x00112000ULL
#define Y700_GCC_USB30_PA   0x00139000ULL
#define Y700_M31_PHY_PA     0x088E3000ULL
#define Y700_QMP_PHY_PA     0x088E8000ULL
#define Y700_QMP_PHY_SIZE   0x4000u
#define Y700_DWC3_CORE_PA   0x0A600000ULL
#define Y700_DWC3_CORE_SIZE 0x10000u
#define Y700_QSCRATCH_DP_PA 0x0A6F8800ULL
#define Y700_QSCRATCH_SIZE  0x400u
#define Y700_TCSR_USB2_PA   0x0F206000ULL

enum {
    UcsiIdle = 0,
    UcsiProbe,
    UcsiClearReset,
    UcsiReset,
    UcsiEnableBasic,
    UcsiGetCap,
    UcsiEnableEvents,
    UcsiGetStatus,
    UcsiNotifyRead,
    UcsiAck
};

#define LAYOUT_LENOVO_HQ    3u

enum {
    CellOff    = 0,
    CellNormal = 1,
    CellFull   = 2,
    CellHeld   = 3
};

enum {
    FldStatus = 0,
    FldPresent,
    FldCapacity,
    FldVoltage,
    FldVoltMax,
    FldCurrent,
    FldChargeLimit,
    FldChargeLimitMax,
    FldTemp,
    FldCycles,
    FldDesign,
    FldFull,
    FldQtiLimitEn,
    FldUsbOnline,
    FldUsbVoltage,
    FldUsbCurrent,
    FldUsbCurrentMax,
    FldUsbInputLimit,
    FldUsbAdapter,
    FldUsbRealType,
    FldHqCpMaster,
    FldHqCpSlave,
    FldHqIbusTotal,
    FldHqChgEn,
    FldHqInputSuspend,
    FldCount
};

#define FLG_SLOW 1u

static const struct {
    uint8_t opcode;
    uint8_t prop;
    uint8_t flags;
} kFieldMap[FldCount] = {
    [FldStatus]         = { PBM_OP_BAT_GET,  0, 0 },
    [FldPresent]        = { PBM_OP_BAT_GET,  2, 0 },
    [FldCapacity]       = { PBM_OP_BAT_GET,  4, 0 },
    [FldVoltage]        = { PBM_OP_BAT_GET,  7, 0 },
    [FldVoltMax]        = { PBM_OP_BAT_GET,  8, FLG_SLOW },
    [FldCurrent]        = { PBM_OP_BAT_GET,  9, 0 },
    [FldChargeLimit]    = { PBM_OP_BAT_GET, 10, 0 },
    [FldChargeLimitMax] = { PBM_OP_BAT_GET, 11, FLG_SLOW },
    [FldTemp]           = { PBM_OP_BAT_GET, 12, 0 },
    [FldCycles]         = { PBM_OP_BAT_GET, 15, FLG_SLOW },
    [FldDesign]         = { PBM_OP_BAT_GET, 16, FLG_SLOW },
    [FldFull]           = { PBM_OP_BAT_GET, 17, FLG_SLOW },
    [FldQtiLimitEn]     = { PBM_OP_BAT_GET, 24, 0 },
    [FldUsbOnline]      = { PBM_OP_USB_GET,  0, 0 },
    [FldUsbVoltage]     = { PBM_OP_USB_GET,  1, 0 },
    [FldUsbCurrent]     = { PBM_OP_USB_GET,  3, 0 },
    [FldUsbCurrentMax]  = { PBM_OP_USB_GET,  4, 0 },
    [FldUsbInputLimit]  = { PBM_OP_USB_GET,  5, 0 },
    [FldUsbAdapter]     = { PBM_OP_USB_GET,  7, 0 },
    [FldUsbRealType]    = { PBM_OP_USB_GET, 11, 0 },
    [FldHqCpMaster]     = { PBM_OP_HQ_GET,   5, FLG_SLOW },
    [FldHqCpSlave]      = { PBM_OP_HQ_GET,   6, FLG_SLOW },
    [FldHqIbusTotal]    = { PBM_OP_HQ_GET,  48, 0 },
    [FldHqChgEn]        = { PBM_OP_HQ_GET,  28, 0 }, /* cached CHARGING_ENABLE: 1 = charge, 0 = bypass */
    [FldHqInputSuspend] = { PBM_OP_HQ_GET,  27, 0 }, /* cached INPUT_SUSPEND: 0 = active */
};

/* Verified Lenovo TB322FU / Qualcomm SM8750 write properties */
#define QTI_BAT_PROP_LIMIT_EN    24u /* battmngr_set_charging_limit::enable */
#define QTI_BAT_PROP_LIMIT_START 25u /* battmngr_set_charging_limit::start_soc */
#define QTI_BAT_PROP_LIMIT_END   26u /* battmngr_set_charging_limit::target_soc */
#define QTI_USB_PROP_ICL          5u /* usb_set_power_supply_properties::USB_ICL (uA or 0xFFFFFFFF) */
#define HQ_PROP_INPUT_SUSPEND    27u /* 0 = active, 1 = suspend USB input */
#define HQ_PROP_CHARGING_ENABLE  28u /* 1 = charging enabled (bypass=0), 0 = bypass charging */

#define RX_RING_SLOTS 32u
#define RX_PKT_MAX    128u
#define SET_QUEUE_MAX 16u

typedef struct {
    uint32_t len;
    uint8_t  bytes[RX_PKT_MAX];
} RxFrame;

typedef struct {
    uint32_t opcode;
    uint32_t prop;
    uint32_t value;
} SetReq;

typedef struct {
    WDFDEVICE           wdfDev;
    WDFWAITLOCK         lifeLock;
    WDFWAITLOCK         opLock;
    WDFSPINLOCK         stateLock;
    WDFSPINLOCK         rxLock;
    WDFTIMER            tick;
    PVOID               battClass;
    WMILIB_CONTEXT      wmi;
    BOOLEAN             wmiRegistered;
    PVOID               pnpNotifyEntry;
    volatile LONG       running;
    volatile LONG       closing;
    KEVENT              closeDoneEvt;

    /* GLink connection state */
    WCHAR               glinkSymBuf[260];
    USHORT              glinkSymLen;
    BOOLEAN             glinkSymPending;
    BOOLEAN             glinkSymRemoved;
    WDFIOTARGET         glinkTarget;
    GLINK_API_INTERFACE glinkApi;
    BOOLEAN             glinkApiReady;
    glink_link_id_type  linkId;
    volatile LONG       linkUp;
    glink_handle_type   chanHandle;
    volatile LONG       chanConnected;
    volatile LONG       chanRemoteDisc;
    volatile LONG       txBusy;
    uint64_t            txStartedMs;
    uint32_t            txSeq;
    uint8_t             txBuf[128];

    /* RX packet ring */
    RxFrame             rxRing[RX_RING_SLOTS];
    uint32_t            rxHead;
    uint32_t            rxCount;

    /* Protocol cycle state */
    BOOLEAN             notifySent;
    BOOLEAN             notifyEnabled;
    BOOLEAN             slowDue;
    BOOLEAN             refreshWanted;
    uint32_t            cursor;      /* 0..FldCount-1 or 0xFF when idle */
    BOOLEAN             getInFlight;
    BOOLEAN             setInFlight;
    BOOLEAN             rawGetInFlight;
    BOOLEAN             rawGetPending;
    uint32_t            rawGetReqOp;
    uint32_t            rawGetReqProp;
    BOOLEAN             notifyReqInFlight;
    SetReq              flightSet;
    SetReq              setQueue[SET_QUEUE_MAX];
    uint32_t            setQueued;
    uint64_t            reqDeadlineMs;
    uint64_t            nextCycleMs;
    uint64_t            nextSlowMs;

    int32_t             val[FldCount];
    uint64_t            validMask;

    /* Sticky slow fields */
    BOOLEAN             cyclesKnown;
    int32_t             cycles;
    uint32_t            designMah;
    uint32_t            fullMah;

    /* Lenovo / Qualcomm Autonomous Charger Supervision */
    BOOLEAN             initSynced;
    BOOLEAN             needRearm;
    BOOLEAN             plugOnline;
    BOOLEAN             sdpIclApplied;
    uint32_t            appliedIclUa;
    BOOLEAN             bypassWanted;
    BOOLEAN             bypassApplied;
    uint32_t            chargeLimitPct;
    uint32_t            appliedLimitPct;
    BOOLEAN             limitSynced;

    /* Dual USB-C UCSI (0x800B) + USBC_PAN (0x800C) + TLMM GPIO 29 Auto-Mux */
    volatile ULONG     *gpio29;
    uint8_t             usbMuxPort;
    uint8_t             usbMuxOverride;
    uint32_t            usbMuxSwitches;
    uint32_t            gpio29Ctl;
    uint32_t            gpio29Io;

    BOOLEAN             panEnableSent;
    BOOLEAN             panInFlight;
    BOOLEAN             panAckPending;
    uint8_t             panAckPort;
    uint8_t             panPort;
    uint8_t             panOrient;
    uint8_t             panMux;
    uint32_t            panCount;
    uint8_t             panRaw[16];

    /* C1 (Long Edge) Native DisplayPort Alt-Mode Bridge (QCDX HPD + FSA4480 + QMP PHY) */
    WDFSPINLOCK         dpLock;
    volatile ULONG     *gpio52;
    volatile ULONG     *gpio53;
    volatile ULONG     *gccQusb2;
    volatile ULONG     *gccUsb;
    volatile ULONG     *m31Phy;
    volatile ULONG     *tcsrUsb2;
    volatile ULONG     *qmpPhy;
    volatile ULONG     *qsDp;
    volatile ULONG     *dwc3;

    /* v1.0.0.15+: NXP PTN3222 @ 0x4F eUSB2 Repeater + SM8750 DWC3 Host Quirks */
    uint8_t             eusbPtnOk;
    uint8_t             eusbPtnMode;      /* 0 = auto (0x00), 1 = manual eusbPtnManual02 */
    uint8_t             eusbPtnManual02;
    uint8_t             eusbPtn02;
    uint8_t             eusbPtn08;
    uint8_t             eusbPtn0A;
    uint8_t             eusbPtn0F;
    uint8_t             eusbPtn10;
    uint8_t             dwc3HostOk;
    uint32_t            eusbTunes;
    uint32_t            dwc3HostTunes;
    uint32_t            dwc3Portsc1;
    uint32_t            dwc3Portsc2;
    uint32_t            dwc3Guctl1;
    uint32_t            dwc3Guctl3;
    uint32_t            dwc3D010;

    /* v1.0.0.16+: SM8750 M31 eUSB2 HS PHY (0x088E3000) + TCSR_USB2_CLKREF (0x0F206008) */
    uint8_t             m31Ok;
    uint8_t             m31Mode;          /* 0 = Android RMW, 1 = UEFI 0x6B */
    uint8_t             tcsrUsb2En;
    uint8_t             qusb2Bcr;
    uint32_t            m31Inits;
    uint32_t            m31R3c;
    uint32_t            m31R50;
    uint32_t            m31R54;
    uint32_t            m31R64;
    uint32_t            m31RB8;
    uint32_t            m31R17c;
    uint32_t            m31R00;
    uint8_t             dpFsaFn12;
    uint8_t             dpFsaSt07;
    uint8_t             dwc3LpmMode;      /* 0 = Lenovo dis-sending-cm-l1-quirk, 1 = nolpm, 2 = susphy, 3 = slpm */
    BOOLEAN             subFsaInited;
    uint8_t             subFsaOk;
    uint8_t             subFsaId;
    uint8_t             subFsaSel;
    uint8_t             subFsaEn;
    uint32_t            dwc3Usb2Cfg;
    uint32_t            dwc3Guctl2;
    uint64_t            fastUsbSyncUntilMs;

    ULONG               dpPort0State;      /* Pointed to by QCDX QueryInterface +0x40 */
    ULONG               dpPort0AltMode;
    ULONG               dpLastSentState;
    LONG                dpQcdxRefCount;
    BOOLEAN             dpQcdxActive;
    PVOID               dpQcdxCtx;
    PFN_QCDX_HPD_EVENT  dpQcdxHpdEvent;
    PFN_QCDX_HPD_IRQ    dpQcdxHpdIrq;
    uint32_t            dpQcdxQueryCount;
    int32_t             dpQcdxEventStatus;
    int32_t             dpQcdxIrqStatus;

    uint8_t             dpLastOrient;
    uint8_t             dpLastMode;
    uint8_t             dpLastDpByte;
    BOOLEAN             dpFsaValid;
    uint8_t             dpFsaOk;
    uint8_t             dpFsaId;
    uint8_t             dpFsaSel;
    uint8_t             dpFsaEn;
    uint32_t            dpFsaGpioCtl[2];

    uint8_t             dpGccClksOk;
    uint32_t            dpQmpSwitches;
    uint32_t            dpQmpTypec;
    uint32_t            dpQmpPhyMode;
    uint32_t            dpQmpPcsStatus;
    uint32_t            dpQmpResult;
    uint32_t            dpUsbClkBefore;
    uint32_t            dpUsbClkAfter;
    int32_t             dpUsbClkStatus;
    uint32_t            dpUsbClkSwitches;

    uint8_t             ucsiStage;
    uint8_t             ucsiNextStage;
    uint8_t             ucsiWire;          /* 0 = send WRITE/READ, 2 = poll READ for CCI */
    uint8_t             ucsiInFlight;      /* 0, UCSI_OP_READ, or UCSI_OP_WRITE */
    BOOLEAN             ucsiInitialized;
    BOOLEAN             ucsiAckConn;
    uint16_t            ucsiVersion;
    uint16_t            ucsiFeatures;
    uint8_t             ucsiConnectors;
    uint8_t             ucsiScanMask;      /* bit 0 = C1, bit 1 = C2 */
    uint8_t             ucsiQueryPort;     /* 1 or 2 */
    uint8_t             ucsiAckPort;       /* 1 or 2 if connector change needs ACK */
    uint8_t             portValidMask;
    uint32_t            portFlags[2];
    uint32_t            portRdo[2];
    uint32_t            ucsiLastCci;
    uint32_t            ucsiNotifies;
    uint32_t            ucsiErrors;
    uint64_t            ucsiCmdMs;
    uint64_t            ucsiPollMs;
    uint64_t            ucsiResetStartMs;
    uint64_t            ucsiRetryMs;
    uint64_t            ucsiNextRefreshMs;

    /* Published snapshot */
    Y700BattDiag        visible;
} DeviceContext;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DeviceContext, GetDevCtx)

static UNICODE_STRING g_ServicePath;

static uint64_t nowMs(void)
{
    return (uint64_t)(KeQueryInterruptTime() / 10000ULL);
}

static uint16_t rdLe16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rdLe32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wrLe32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static BOOLEAN hasFld(const DeviceContext *d, unsigned f)
{
    return (d->validMask & (1ULL << f)) != 0;
}

static BOOLEAN wantFld(const DeviceContext *d, unsigned f)
{
    if (f >= FldCount) return FALSE;
    if ((kFieldMap[f].flags & FLG_SLOW) && !d->slowDue) return FALSE;
    return TRUE;
}

static ULONG calcPowerFlags(const Y700BattDiag *r)
{
    ULONG flags = 0;
    /* Use ADSP usbOnline (USB_GET 0) rather than VBUS >= 4.2V so sourcing 5V OTG
     * to a passive USB dock/flash drive does not falsely report AC power online. */
    if (r->usbOnline != 0) {
        flags |= BATTERY_POWER_ON_LINE;
        if (!r->bypassMode && r->cellPhase != CellFull && r->cellPhase != CellHeld &&
            (r->status == 1 || r->currentMa > 30)) {
            flags |= BATTERY_CHARGING;
        }
    } else {
        flags |= BATTERY_DISCHARGING;
    }
    return flags;
}

static Y700BattDiag getSnapshot(DeviceContext *d)
{
    WdfSpinLockAcquire(d->stateLock);
    Y700BattDiag s = d->visible;
    WdfSpinLockRelease(d->stateLock);
    return s;
}

static void publishDiag(DeviceContext *d, const Y700BattDiag *next)
{
    BOOLEAN notify = FALSE;
    WdfSpinLockAcquire(d->stateLock);
    const Y700BattDiag *prev = &d->visible;
    if (prev->valid != next->valid ||
        (next->valid && (prev->tag != next->tag ||
                         prev->soc100 != next->soc100 ||
                         prev->voltageMv != next->voltageMv ||
                         prev->rateMw != next->rateMw ||
                         calcPowerFlags(prev) != calcPowerFlags(next)))) {
        notify = TRUE;
    }
    d->visible = *next;
    WdfSpinLockRelease(d->stateLock);

    if (notify) {
        WdfWaitLockAcquire(d->lifeLock, NULL);
        if (d->battClass) {
            (void)BatteryClassStatusNotify(d->battClass);
        }
        WdfWaitLockRelease(d->lifeLock);
    }
}

/* ---- BattC Miniport Callbacks ---- */
static NTSTATUS battQueryTag(PVOID ctx, PULONG outTag)
{
    Y700BattDiag r = getSnapshot((DeviceContext *)ctx);
    *outTag = r.valid ? r.tag : BATTERY_TAG_INVALID;
    return r.valid ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

static NTSTATUS battQueryStatus(PVOID ctx, ULONG tag, PBATTERY_STATUS out)
{
    Y700BattDiag r = getSnapshot((DeviceContext *)ctx);
    if (!r.valid || tag != r.tag) return STATUS_NO_SUCH_DEVICE;
    out->PowerState = calcPowerFlags(&r);
    out->Capacity   = (r.soc100 <= 10000u) ? r.soc100 : 10000u;
    out->Voltage    = (r.voltageMv > 0) ? (ULONG)r.voltageMv : BATTERY_UNKNOWN_VOLTAGE;
    out->Rate       = (LONG)r.rateMw;
    return STATUS_SUCCESS;
}

static NTSTATUS battQueryInfo(
    PVOID ctx,
    ULONG tag,
    BATTERY_QUERY_INFORMATION_LEVEL level,
    LONG atRate,
    PVOID buffer,
    ULONG bufferLen,
    PULONG returnedLen)
{
    UNREFERENCED_PARAMETER(atRate);
    Y700BattDiag r = getSnapshot((DeviceContext *)ctx);
    *returnedLen = 0;
    if (!r.valid || tag != r.tag) return STATUS_NO_SUCH_DEVICE;

    BATTERY_INFORMATION bi;
    RtlZeroMemory(&bi, sizeof(bi));
    bi.Capabilities        = BATTERY_SYSTEM_BATTERY | BATTERY_CAPACITY_RELATIVE;
    bi.Technology          = 1;
    bi.Chemistry[0]        = 'L';
    bi.Chemistry[1]        = 'I';
    bi.Chemistry[2]        = 'O';
    bi.Chemistry[3]        = 'N';
    bi.DesignedCapacity    = 10000;
    bi.FullChargedCapacity = 10000;
    bi.DefaultAlert1       = 500;
    bi.DefaultAlert2       = 1000;
    bi.CycleCount          = (r.cycles > 0) ? (ULONG)r.cycles : 0;

    static const BATTERY_REPORTING_SCALE scale = { 1, 10000 };
    static const WCHAR devName[] = L"Y700 TB322FU";
    static const WCHAR mfgName[] = L"Lenovo";
    static const WCHAR uniqueId[] = L"ERHAI-BATTERY-INTERNAL";
    ULONG tempDeciK = (r.tempCentiC > -4000 && r.tempCentiC < 10000)
        ? (ULONG)(2732 + (r.tempCentiC / 10))
        : 2982;
    ULONG estTime = BATTERY_UNKNOWN_TIME;
    if (!(calcPowerFlags(&r) & BATTERY_POWER_ON_LINE) && r.rateMw < -200 && r.designMah > 0) {
        uint64_t fullMwh = (uint64_t)(r.fullMah ? r.fullMah : 7600u) * 3880ULL / 1000ULL;
        uint64_t remMwh  = fullMwh * r.soc100 / 10000ULL;
        uint64_t secs    = (remMwh * 3600ULL) / (uint64_t)(-r.rateMw);
        if (secs > 0 && secs < 360000ULL) estTime = (ULONG)secs;
    }

    const void *src = NULL;
    ULONG sz = 0;
    switch (level) {
    case BatteryInformation:
        src = &bi; sz = sizeof(bi); break;
    case BatteryGranularityInformation:
        src = &scale; sz = sizeof(scale); break;
    case BatteryTemperature:
        src = &tempDeciK; sz = sizeof(tempDeciK); break;
    case BatteryEstimatedTime:
        src = &estTime; sz = sizeof(estTime); break;
    case BatteryDeviceName:
        src = devName; sz = sizeof(devName); break;
    case BatteryManufactureName:
        src = mfgName; sz = sizeof(mfgName); break;
    case BatteryUniqueID:
        src = uniqueId; sz = sizeof(uniqueId); break;
    default:
        return STATUS_NOT_SUPPORTED;
    }
    *returnedLen = sz;
    if (bufferLen < sz) return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(buffer, src, sz);
    return STATUS_SUCCESS;
}

static NTSTATUS battSetInfo(PVOID ctx, ULONG tag, BATTERY_SET_INFORMATION_LEVEL level, PVOID buffer)
{
    UNREFERENCED_PARAMETER(ctx);
    UNREFERENCED_PARAMETER(tag);
    UNREFERENCED_PARAMETER(level);
    UNREFERENCED_PARAMETER(buffer);
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS battSetStatusNotify(PVOID ctx, ULONG tag, PBATTERY_NOTIFY notify)
{
    UNREFERENCED_PARAMETER(notify);
    Y700BattDiag r = getSnapshot((DeviceContext *)ctx);
    return (r.valid && r.tag == tag) ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

static NTSTATUS battDisableStatusNotify(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS wmiQueryRegInfo(
    PDEVICE_OBJECT devObj,
    PULONG regFlags,
    PUNICODE_STRING instanceName,
    PUNICODE_STRING *regPath,
    PUNICODE_STRING mofResourceName,
    PDEVICE_OBJECT *pdo)
{
    UNREFERENCED_PARAMETER(instanceName);
    UNREFERENCED_PARAMETER(mofResourceName);
    *regFlags = WMIREG_FLAG_INSTANCE_PDO;
    *regPath  = &g_ServicePath;
    *pdo      = WdfDeviceWdmGetPhysicalDevice(WdfWdmDeviceGetWdfDeviceHandle(devObj));
    return STATUS_SUCCESS;
}

static NTSTATUS wmiQueryDataBlock(
    PDEVICE_OBJECT devObj,
    PIRP irp,
    ULONG guidIndex,
    ULONG instanceIndex,
    ULONG instanceCount,
    PULONG instanceLenArray,
    ULONG bufferAvail,
    PUCHAR buffer)
{
    UNREFERENCED_PARAMETER(instanceIndex);
    UNREFERENCED_PARAMETER(instanceCount);
    DeviceContext *d = GetDevCtx(WdfWdmDeviceGetWdfDeviceHandle(devObj));
    NTSTATUS st = BatteryClassQueryWmiDataBlock(d->battClass, devObj, irp, guidIndex, instanceLenArray, bufferAvail, buffer);
    if (st == STATUS_WMI_GUID_NOT_FOUND) {
        return WmiCompleteRequest(devObj, irp, st, 0, IO_NO_INCREMENT);
    }
    return st;
}

/* ---- GLink Callbacks (may run at DISPATCH_LEVEL) ---- */
static BOOLEAN asciiEq(const char *a, const char *b)
{
    if (!a || !b) return FALSE;
    while (*a && *b) {
        if (*a != *b) return FALSE;
        a++; b++;
    }
    return *a == *b;
}

static void onGlinkLinkState(const glink_link_info_type *info, void *priv)
{
    DeviceContext *d = (DeviceContext *)priv;
    if (!d || !info) return;
    if (InterlockedCompareExchange(&d->closing, 0, 0)) return;
    if (info->remote_ss && !asciiEq(info->remote_ss, "lpass")) return;
    if (info->link_state == 0) {
        InterlockedExchange(&d->linkUp, 1);
    } else if (info->link_state == 1) {
        InterlockedExchange(&d->linkUp, 0);
        InterlockedExchange(&d->chanConnected, 0);
    }
    if (!InterlockedCompareExchange(&d->closing, 0, 0) &&
        InterlockedCompareExchange(&d->running, 0, 0)) {
        WdfTimerStart(d->tick, WDF_REL_TIMEOUT_IN_MS(15));
    }
}

static void onGlinkRx(
    glink_handle_type handle,
    const void *priv,
    const void *pkt_priv,
    const void *ptr,
    size_t size,
    size_t intent_used)
{
    UNREFERENCED_PARAMETER(pkt_priv);
    UNREFERENCED_PARAMETER(intent_used);
    DeviceContext *d = (DeviceContext *)priv;
    if (!d) return;
    LONG isClosing = InterlockedCompareExchange(&d->closing, 0, 0);
    if (!isClosing && ptr && size >= 12 && size <= RX_PKT_MAX) {
        WdfSpinLockAcquire(d->rxLock);
        if (d->rxCount < RX_RING_SLOTS) {
            uint32_t idx = (d->rxHead + d->rxCount) % RX_RING_SLOTS;
            d->rxRing[idx].len = (uint32_t)size;
            RtlCopyMemory(d->rxRing[idx].bytes, ptr, size);
            d->rxCount++;
        }
        WdfSpinLockRelease(d->rxLock);
    }
    int (*rxDoneFn)(glink_handle_type, const void *, BOOLEAN) = d->glinkApi.GLinkRxDone;
    if (rxDoneFn && ptr) {
        (void)rxDoneFn(handle, ptr, isClosing ? FALSE : TRUE);
    }
    if (!isClosing && InterlockedCompareExchange(&d->running, 0, 0)) {
        WdfTimerStart(d->tick, WDF_REL_TIMEOUT_IN_MS(5));
    }
}

static void onGlinkTxDone(
    glink_handle_type handle,
    const void *priv,
    const void *pkt_priv,
    const void *ptr,
    size_t size)
{
    UNREFERENCED_PARAMETER(handle);
    UNREFERENCED_PARAMETER(pkt_priv);
    UNREFERENCED_PARAMETER(ptr);
    UNREFERENCED_PARAMETER(size);
    DeviceContext *d = (DeviceContext *)priv;
    if (!d) return;
    InterlockedExchange(&d->txBusy, 0);
    if (!InterlockedCompareExchange(&d->closing, 0, 0) &&
        InterlockedCompareExchange(&d->running, 0, 0)) {
        WdfTimerStart(d->tick, WDF_REL_TIMEOUT_IN_MS(5));
    }
}

static void onGlinkState(glink_handle_type handle, const void *priv, uint32_t event)
{
    DeviceContext *d = (DeviceContext *)priv;
    if (!d) return;
    LONG isClosing = InterlockedCompareExchange(&d->closing, 0, 0);
    if (event == 0) { /* GLINK_CONNECTED */
        if (!isClosing && d->glinkApi.GLinkQueueRxIntent) {
            for (unsigned i = 0; i < 4; i++) {
                (void)d->glinkApi.GLinkQueueRxIntent(handle, d, 0x400);
            }
        }
        if (!isClosing) {
            InterlockedExchange(&d->chanConnected, 1);
        }
    } else if (event == 1) { /* GLINK_LOCAL_DISCONNECTED */
        InterlockedExchange(&d->chanConnected, 0);
        KeSetEvent(&d->closeDoneEvt, IO_NO_INCREMENT, FALSE);
    } else if (event == 2) { /* GLINK_REMOTE_DISCONNECTED */
        InterlockedExchange(&d->chanConnected, 0);
        if (!isClosing) {
            InterlockedExchange(&d->chanRemoteDisc, 1);
        }
    }
    if (!isClosing && InterlockedCompareExchange(&d->running, 0, 0)) {
        WdfTimerStart(d->tick, WDF_REL_TIMEOUT_IN_MS(10));
    }
}

static BOOLEAN onGlinkRxIntentReq(glink_handle_type handle, const void *priv, size_t req_size)
{
    DeviceContext *d = (DeviceContext *)priv;
    if (!d || InterlockedCompareExchange(&d->closing, 0, 0) || !d->glinkApi.GLinkQueueRxIntent) return FALSE;
    size_t sz = (req_size > 0x400) ? req_size : 0x400;
    return (d->glinkApi.GLinkQueueRxIntent(handle, d, sz) == 0) ? TRUE : FALSE;
}

static void onGlinkRxIntent(glink_handle_type handle, const void *priv, size_t size)
{
    UNREFERENCED_PARAMETER(handle);
    UNREFERENCED_PARAMETER(priv);
    UNREFERENCED_PARAMETER(size);
}

static void onGlinkRxSigs(glink_handle_type handle, const void *priv, uint32_t prev, uint32_t curr)
{
    UNREFERENCED_PARAMETER(handle);
    UNREFERENCED_PARAMETER(priv);
    UNREFERENCED_PARAMETER(prev);
    UNREFERENCED_PARAMETER(curr);
}

static void onGlinkAbort(glink_handle_type handle, const void *priv, const void *pkt_priv)
{
    UNREFERENCED_PARAMETER(handle);
    UNREFERENCED_PARAMETER(priv);
    UNREFERENCED_PARAMETER(pkt_priv);
}

static NTSTATUS onGlinkPnpNotify(PVOID notificationStruct, PVOID context)
{
    DeviceContext *d = (DeviceContext *)context;
    PDEVICE_INTERFACE_CHANGE_NOTIFICATION n = (PDEVICE_INTERFACE_CHANGE_NOTIFICATION)notificationStruct;
    if (!d || !n) return STATUS_SUCCESS;

    if (RtlCompareMemory(&n->Event, &kGuidDevInterfaceArrival, sizeof(GUID)) == sizeof(GUID)) {
        if (n->SymbolicLinkName && n->SymbolicLinkName->Buffer && n->SymbolicLinkName->Length > 0) {
            USHORT maxBytes = (USHORT)((RTL_NUMBER_OF(d->glinkSymBuf) - 1) * sizeof(WCHAR));
            USHORT copyBytes = (n->SymbolicLinkName->Length < maxBytes) ? n->SymbolicLinkName->Length : maxBytes;
            WdfSpinLockAcquire(d->rxLock);
            RtlZeroMemory(d->glinkSymBuf, sizeof(d->glinkSymBuf));
            RtlCopyMemory(d->glinkSymBuf, n->SymbolicLinkName->Buffer, copyBytes);
            d->glinkSymLen = copyBytes;
            d->glinkSymPending = TRUE;
            d->glinkSymRemoved = FALSE;
            WdfSpinLockRelease(d->rxLock);
            if (InterlockedCompareExchange(&d->running, 0, 0)) {
                WdfTimerStart(d->tick, WDF_REL_TIMEOUT_IN_MS(20));
            }
        }
    } else if (RtlCompareMemory(&n->Event, &kGuidDevInterfaceRemoval, sizeof(GUID)) == sizeof(GUID)) {
        WdfSpinLockAcquire(d->rxLock);
        d->glinkSymRemoved = TRUE;
        WdfSpinLockRelease(d->rxLock);
        if (InterlockedCompareExchange(&d->running, 0, 0)) {
            WdfTimerStart(d->tick, WDF_REL_TIMEOUT_IN_MS(20));
        }
    }
    return STATUS_SUCCESS;
}

/* ---- Set Queue Helpers ---- */
static void queueSet(DeviceContext *d, uint32_t opcode, uint32_t prop, uint32_t value)
{
    for (uint32_t i = 0; i < d->setQueued; i++) {
        if (d->setQueue[i].opcode == opcode && d->setQueue[i].prop == prop) {
            d->setQueue[i].value = value;
            return;
        }
    }
    if (d->setQueued < SET_QUEUE_MAX) {
        d->setQueue[d->setQueued].opcode = opcode;
        d->setQueue[d->setQueued].prop   = prop;
        d->setQueue[d->setQueued].value  = value;
        d->setQueued++;
    }
}

static void queueChargeLimitConfig(DeviceContext *d)
{
    if (d->chargeLimitPct >= 55u && d->chargeLimitPct <= 99u) {
        uint32_t endPct   = d->chargeLimitPct;
        uint32_t startPct = (endPct > 5u) ? (endPct - 5u) : 50u;
        queueSet(d, PBM_OP_BAT_SET, QTI_BAT_PROP_LIMIT_END,   endPct);
        queueSet(d, PBM_OP_BAT_SET, QTI_BAT_PROP_LIMIT_START, startPct);
        queueSet(d, PBM_OP_BAT_SET, QTI_BAT_PROP_LIMIT_EN,    1u);
    } else {
        /* Disable Qualcomm battmngr_set_charging_limit (which defaults to 80% if enabled!) */
        queueSet(d, PBM_OP_BAT_SET, QTI_BAT_PROP_LIMIT_EN, 0u);
    }
    d->appliedLimitPct = d->chargeLimitPct;
    d->limitSynced     = TRUE;
}

/* ---- Lenovo TB322FU TLMM GPIO 29 Dual USB-C Data Mux ---- */
static void syncGpio29Readback(DeviceContext *d)
{
    if (!d->gpio29) {
        d->usbMuxPort = 0;
        d->gpio29Ctl  = 0;
        d->gpio29Io   = 0;
        return;
    }
    uint32_t ctl = d->gpio29[0];
    uint32_t io  = d->gpio29[1];
    d->gpio29Ctl  = ctl;
    d->gpio29Io   = io;
    d->usbMuxPort = ((io & 2u) != 0) ? 2u : 1u;
}

static BOOLEAN applyGpio29Mux(DeviceContext *d, uint8_t targetPort)
{
    if (!d->gpio29 || (targetPort != 1u && targetPort != 2u)) return FALSE;
    uint32_t ctl = d->gpio29[0];
    uint32_t io  = d->gpio29[1];
    /* Guard: refuse alternate functions (FUNC_SEL != 0) or island-owned pin (EGPIO). */
    if ((ctl & 0x3Cu) != 0 || (ctl & 0x1800u) == 0x800u) {
        d->gpio29Ctl = ctl;
        d->gpio29Io  = io;
        return FALSE;
    }
    uint32_t level = (targetPort == 2u) ? 2u : 0u;
    if ((ctl & 0x200u) && ((io & 2u) == level)) {
        d->gpio29Ctl  = ctl;
        d->gpio29Io   = io;
        d->usbMuxPort = targetPort;
        return TRUE;
    }
    d->gpio29[1] = level;
    KeMemoryBarrier();
    d->gpio29[0] = ctl | 0x200u;
    KeMemoryBarrier();
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
        LARGE_INTEGER delay10ms;
        delay10ms.QuadPart = -100000LL; /* 10 ms settle, matching stock ucsi_qti_glink.ko */
        (void)KeDelayExecutionThread(KernelMode, FALSE, &delay10ms);
    }
    ctl = d->gpio29[0];
    io  = d->gpio29[1];
    d->gpio29Ctl  = ctl;
    d->gpio29Io   = io;
    d->usbMuxPort = ((io & 2u) != 0) ? 2u : 1u;
    d->usbMuxSwitches++;
    return ((ctl & 0x23Cu) == 0x200u) && ((io & 2u) == level);
}

static BOOLEAN ucsiPortHasData(uint32_t flags)
{
    uint32_t connected = (flags >> 19) & 1u;
    if (!connected) return FALSE;
    uint32_t provider  = (flags >> 20) & 1u;
    uint32_t opMode    = (flags >> 16) & 7u;
    uint32_t usbFlag   = (flags >> 21) & 1u;
    uint32_t partner   = (flags >> 29) & 7u;
    /* Pure PD/PPS wall charger: connected + sink + PD + PartnerFlags.USB == 0.
     * Never let a pure charger steal the shared DWC3 data mux from the other port! */
    if (!provider && opMode == 3u && !usbFlag) return FALSE;
    /* Data partner: DFP(1), UFP(2), PoweredCable+UFP(4), or we are sourcing 5V OTG (provider=1). */
    return (provider != 0 || partner == 1u || partner == 2u || partner == 4u) ? TRUE : FALSE;
}

static void publishUcsiSnapshot(DeviceContext *d)
{
    syncGpio29Readback(d);

    WdfSpinLockAcquire(d->stateLock);
    d->visible.ucsiReady         = d->ucsiInitialized ? 1 : 0;
    d->visible.ucsiStage         = d->ucsiStage;
    d->visible.ucsiConnectors    = d->ucsiConnectors;
    d->visible.usbMuxPort        = d->usbMuxPort;
    d->visible.usbMuxOverride    = d->usbMuxOverride;
    d->visible.gpio29Mapped      = (d->gpio29 != NULL) ? 1 : 0;
    d->visible.panPort           = d->panPort;
    d->visible.panOrient         = d->panOrient;
    d->visible.panMux            = d->panMux;
    d->visible.portValidMask     = d->portValidMask;
    d->visible.ucsiVersion       = d->ucsiVersion;
    d->visible.portFlags[0]      = d->portFlags[0];
    d->visible.portFlags[1]      = d->portFlags[1];
    d->visible.portRdo[0]        = d->portRdo[0];
    d->visible.portRdo[1]        = d->portRdo[1];
    d->visible.ucsiLastCci       = d->ucsiLastCci;
    d->visible.ucsiNotifies      = d->ucsiNotifies;
    d->visible.ucsiErrors        = d->ucsiErrors;
    d->visible.panCount          = d->panCount;
    d->visible.usbMuxSwitches    = d->usbMuxSwitches;
    d->visible.gpio29Ctl         = d->gpio29Ctl;
    d->visible.gpio29Io          = d->gpio29Io;

    d->visible.dpQcdxActive      = d->dpQcdxActive ? 1 : 0;
    d->visible.dpPort0State      = (uint8_t)d->dpPort0State;
    d->visible.dpPort0AltMode    = (uint8_t)d->dpPort0AltMode;
    d->visible.dpLastOrient      = d->dpLastOrient;
    d->visible.dpLastMode        = d->dpLastMode;
    d->visible.dpLastDpByte      = d->dpLastDpByte;
    d->visible.dpFsaOk           = d->dpFsaOk;
    d->visible.dpFsaId           = d->dpFsaId;
    d->visible.dpFsaSel          = d->dpFsaSel;
    d->visible.dpFsaEn           = d->dpFsaEn;
    d->visible.dpQmpMapOk        = (d->qmpPhy != NULL) ? 1 : 0;
    d->visible.dpGccClksOk       = d->dpGccClksOk;
    d->visible.dpQcdxQueryCount  = d->dpQcdxQueryCount;
    d->visible.dpQcdxEventStatus = d->dpQcdxEventStatus;
    d->visible.dpQcdxIrqStatus   = d->dpQcdxIrqStatus;
    d->visible.dpQmpSwitches     = d->dpQmpSwitches;
    d->visible.dpQmpTypec        = d->dpQmpTypec;
    d->visible.dpQmpPhyMode      = d->dpQmpPhyMode;
    d->visible.dpQmpPcsStatus    = d->dpQmpPcsStatus;
    d->visible.dpQmpResult       = d->dpQmpResult;
    d->visible.dpUsbClkBefore    = d->dpUsbClkBefore;
    d->visible.dpUsbClkAfter     = d->dpUsbClkAfter;
    d->visible.dpUsbClkStatus    = d->dpUsbClkStatus;
    d->visible.dpUsbClkSwitches  = d->dpUsbClkSwitches;
    d->visible.dpFsaGpioCtl[0]   = d->dpFsaGpioCtl[0];
    d->visible.dpFsaGpioCtl[1]   = d->dpFsaGpioCtl[1];
    RtlCopyMemory(d->visible.panRaw, d->panRaw, sizeof(d->visible.panRaw));

    d->visible.eusbPtnOk         = d->eusbPtnOk;
    d->visible.eusbPtnMode       = d->eusbPtnMode;
    d->visible.eusbPtn02         = d->eusbPtn02;
    d->visible.eusbPtn08         = d->eusbPtn08;
    d->visible.eusbPtn0A         = d->eusbPtn0A;
    d->visible.eusbPtn0F         = d->eusbPtn0F;
    d->visible.eusbPtn10         = d->eusbPtn10;
    d->visible.dwc3HostOk        = d->dwc3HostOk;
    d->visible.eusbTunes         = d->eusbTunes;
    d->visible.dwc3HostTunes     = d->dwc3HostTunes;
    d->visible.dwc3Portsc1       = d->dwc3Portsc1;
    d->visible.dwc3Portsc2       = d->dwc3Portsc2;
    d->visible.dwc3Guctl1        = d->dwc3Guctl1;
    d->visible.dwc3Guctl3        = d->dwc3Guctl3;
    d->visible.dwc3D010          = d->dwc3D010;

    d->visible.m31Ok             = d->m31Ok;
    d->visible.m31Mode           = d->m31Mode;
    d->visible.tcsrUsb2En        = d->tcsrUsb2En;
    d->visible.qusb2Bcr          = d->qusb2Bcr;
    d->visible.m31Inits          = d->m31Inits;
    d->visible.m31R3c            = d->m31R3c;
    d->visible.m31R50            = d->m31R50;
    d->visible.m31R54            = d->m31R54;
    d->visible.m31R64            = d->m31R64;
    d->visible.m31RB8            = d->m31RB8;
    d->visible.m31R17c           = d->m31R17c;
    d->visible.dpFsaFn12         = d->dpFsaFn12;
    d->visible.dpFsaSt07         = d->dpFsaSt07;
    d->visible.dwc3LpmMode       = d->dwc3LpmMode;
    d->visible.subFsaOk          = d->subFsaOk;
    d->visible.subFsaId          = d->subFsaId;
    d->visible.subFsaSel         = d->subFsaSel;
    d->visible.subFsaEn          = d->subFsaEn;
    d->visible.m31R00            = d->m31R00;
    d->visible.dwc3Usb2Cfg       = d->dwc3Usb2Cfg;
    d->visible.dwc3Guctl2        = d->dwc3Guctl2;
    WdfSpinLockRelease(d->stateLock);
}

/* ============================================================================
 * C1 (Long Edge) Native DisplayPort Alt-Mode Bridge:
 *   1. TLMM GPIO 52 (SDA) / GPIO 53 (SCL) Open-Drain I2C -> FSA4480 @ 0x43
 *   2. SM8750 QMP USB3/DP Combo PHY (0x088E8000) + QSCRATCH (0x0A6F8808)
 *      guarded by GCC USB30 clocks (0x00139000)
 *   3. Qualcomm Adreno qcdxkm8750.sys Type-C DP HPD Interface
 * ============================================================================ */

typedef struct {
    uint16_t off;
    uint8_t  val;
} QmpRegInit;

/* Verified identical between Y700 TB322FU live.dts (ssphy@88e8000) and SM8750 QMP DP bridge */
static const QmpRegInit kQmpComInit[48] = {
    {0x000,0xc0},{0x004,0x01},{0x010,0x02},{0x014,0x16},{0x018,0x36},{0x01c,0x04},{0x020,0x16},{0x024,0x41},
    {0x028,0x41},{0x02c,0x00},{0x030,0x55},{0x034,0x75},{0x038,0x01},{0x03c,0x01},{0x048,0x25},{0x04c,0x02},
    {0x050,0x5c},{0x054,0x0f},{0x058,0x5c},{0x05c,0x0f},{0x060,0xc0},{0x064,0x01},{0x070,0x02},{0x074,0x16},
    {0x078,0x36},{0x080,0x08},{0x084,0x1a},{0x088,0x41},{0x08c,0x00},{0x090,0x55},{0x094,0x75},{0x098,0x01},
    {0x0a8,0x25},{0x0ac,0x02},{0x0bc,0x0a},{0x0c0,0x01},{0x0cc,0x62},{0x0d0,0x02},{0x0e8,0x0c},{0x110,0x1a},
    {0x124,0x14},{0x140,0x04},{0x170,0x20},{0x174,0x16},{0x1a4,0xb6},{0x1a8,0x4a},{0x1ac,0x36},{0x1b4,0x0c}
};

static const QmpRegInit kQmpRxInit[40] = {
    {0x008,0x0a},{0x014,0x06},{0x030,0x2f},{0x034,0x7f},{0x03c,0xff},{0x040,0x0f},{0x044,0x99},{0x04c,0x08},
    {0x050,0x08},{0x054,0x00},{0x058,0x0a},{0x060,0x20},{0x0d4,0x54},{0x0d8,0x0f},{0x0dc,0x13},{0x0ec,0x0e},
    {0x0f0,0x4a},{0x0f4,0x0a},{0x0f8,0x07},{0x0fc,0x00},{0x110,0x27},{0x118,0x0c},{0x11c,0x04},{0x124,0x0e},
    {0x15c,0x3f},{0x160,0xbf},{0x164,0xff},{0x168,0xdf},{0x16c,0xed},{0x170,0x19},{0x174,0x09},{0x178,0x91},
    {0x17c,0xb7},{0x180,0xaa},{0x1a0,0x04},{0x1a4,0x38},{0x1a8,0x0c},{0x1b0,0x10},{0x1e4,0x14},{0x1f8,0x08}
};

/* ---- TLMM GPIO 52 (SDA) / GPIO 53 (SCL) Open-Drain I2C for FSA4480 @ 0x43 ---- */
typedef struct {
    volatile ULONG *pin[2];
    uint32_t        savedCtl[2];
    uint32_t        savedIo[2];
    uint32_t        freeCtl[2];
    BOOLEAN         taken;
} FsaI2cBus;

static uint32_t fsaPinRd(volatile ULONG *p, unsigned idx) { return READ_REGISTER_ULONG(p + idx); }
static void fsaPinWr(volatile ULONG *p, unsigned idx, uint32_t v) { WRITE_REGISTER_ULONG(p + idx, v); KeMemoryBarrier(); }

static void fsaDrive(FsaI2cBus *b, unsigned idx, BOOLEAN releaseLine)
{
    uint32_t v = b->freeCtl[idx] | (releaseLine ? 0u : 0x200u);
    fsaPinWr(b->pin[idx], 0, v);
}

static BOOLEAN fsaSense(FsaI2cBus *b, unsigned idx)
{
    return (fsaPinRd(b->pin[idx], 1) & 1u) != 0;
}

static BOOLEAN fsaBusAcquire(DeviceContext *d, FsaI2cBus *b)
{
    RtlZeroMemory(b, sizeof(*b));
    if (!d->gpio52 || !d->gpio53) return FALSE;
    b->pin[0] = d->gpio52;
    b->pin[1] = d->gpio53;
    for (unsigned i = 0; i < 2; i++) {
        uint32_t ctl = fsaPinRd(b->pin[i], 0);
        uint32_t io  = fsaPinRd(b->pin[i], 1);
        d->dpFsaGpioCtl[i] = ctl;
        b->savedCtl[i] = ctl;
        b->savedIo[i]  = io;
        if (ctl == 0xFFFFFFFFu) return FALSE;
        /* Function 0 (GPIO), input (OE=0), pull-up (3); enable APPS eGPIO bit 12 if bit 11 present */
        b->freeCtl[i] = (ctl & ~0x3FFu) | 3u | ((ctl & 0x800u) ? 0x1000u : 0u);
    }
    b->taken = TRUE;
    for (unsigned i = 0; i < 2; i++) {
        fsaPinWr(b->pin[i], 1, 0);
        fsaPinWr(b->pin[i], 0, b->freeCtl[i]);
    }
    KeStallExecutionProcessor(12);
    if (!fsaSense(b, 0) || !fsaSense(b, 1)) {
        for (unsigned i = 2; i--; ) {
            fsaPinWr(b->pin[i], 0, b->freeCtl[i]);
            fsaPinWr(b->pin[i], 1, b->savedIo[i] & 2u);
            fsaPinWr(b->pin[i], 0, b->savedCtl[i]);
        }
        b->taken = FALSE;
        return FALSE;
    }
    return TRUE;
}

static void fsaBusRelease(FsaI2cBus *b)
{
    if (!b->taken) return;
    for (unsigned i = 2; i--; ) {
        fsaPinWr(b->pin[i], 0, b->freeCtl[i]);
        fsaPinWr(b->pin[i], 1, b->savedIo[i] & 2u);
        fsaPinWr(b->pin[i], 0, b->savedCtl[i]);
    }
    b->taken = FALSE;
}

static void fsaSda(FsaI2cBus *b, BOOLEAN rel) { fsaDrive(b, 0, rel); KeStallExecutionProcessor(5); }
static BOOLEAN fsaScl(FsaI2cBus *b, BOOLEAN rel)
{
    fsaDrive(b, 1, rel);
    if (rel) {
        for (unsigned n = 0; !fsaSense(b, 1); n++) {
            if (n >= 400u) return FALSE;
            KeStallExecutionProcessor(5);
        }
    }
    KeStallExecutionProcessor(5);
    return TRUE;
}

static BOOLEAN fsaStart(FsaI2cBus *b)
{
    fsaSda(b, TRUE);
    if (!fsaScl(b, TRUE) || !fsaSense(b, 0)) return FALSE;
    fsaSda(b, FALSE);
    return fsaScl(b, FALSE);
}

static BOOLEAN fsaStop(FsaI2cBus *b)
{
    fsaScl(b, FALSE);
    fsaSda(b, FALSE);
    BOOLEAN ok = fsaScl(b, TRUE);
    fsaSda(b, TRUE);
    return ok && fsaSense(b, 0);
}

static BOOLEAN fsaSendByte(FsaI2cBus *b, uint8_t v)
{
    for (unsigned mask = 0x80u; mask != 0; mask >>= 1) {
        fsaSda(b, (v & mask) != 0);
        if (!fsaScl(b, TRUE)) return FALSE;
        if ((v & mask) && !fsaSense(b, 0)) return FALSE;
        fsaScl(b, FALSE);
    }
    fsaSda(b, TRUE);
    if (!fsaScl(b, TRUE)) return FALSE;
    BOOLEAN ack = !fsaSense(b, 0);
    fsaScl(b, FALSE);
    return ack;
}

static BOOLEAN fsaRecvByteNack(FsaI2cBus *b, uint8_t *out)
{
    uint8_t v = 0;
    fsaSda(b, TRUE);
    for (unsigned i = 0; i < 8; i++) {
        if (!fsaScl(b, TRUE)) return FALSE;
        v = (uint8_t)((v << 1) | (fsaSense(b, 0) ? 1u : 0u));
        fsaScl(b, FALSE);
    }
    if (!fsaScl(b, TRUE)) return FALSE; /* NACK */
    fsaScl(b, FALSE);
    *out = v;
    return TRUE;
}

static BOOLEAN i2cBusReadReg(DeviceContext *d, uint8_t addr, uint8_t reg, uint8_t *val)
{
    FsaI2cBus bus;
    if (!fsaBusAcquire(d, &bus)) return FALSE;
    BOOLEAN ok = fsaStart(&bus) &&
                 fsaSendByte(&bus, (uint8_t)(addr << 1)) &&
                 fsaSendByte(&bus, reg) &&
                 fsaStart(&bus) &&
                 fsaSendByte(&bus, (uint8_t)((addr << 1) | 1u)) &&
                 fsaRecvByteNack(&bus, val);
    ok = fsaStop(&bus) && ok;
    fsaBusRelease(&bus);
    return ok;
}

static BOOLEAN i2cBusWriteReg(DeviceContext *d, uint8_t addr, uint8_t reg, uint8_t val)
{
    FsaI2cBus bus;
    if (!fsaBusAcquire(d, &bus)) return FALSE;
    BOOLEAN ok = fsaStart(&bus) &&
                 fsaSendByte(&bus, (uint8_t)(addr << 1)) &&
                 fsaSendByte(&bus, reg) &&
                 fsaSendByte(&bus, val);
    ok = fsaStop(&bus) && ok;
    fsaBusRelease(&bus);
    return ok;
}

static BOOLEAN fsa4480ReadReg(DeviceContext *d, uint8_t reg, uint8_t *val)
{
    return i2cBusReadReg(d, Y700_FSA4480_ADDR, reg, val);
}

static BOOLEAN fsa4480WriteReg(DeviceContext *d, uint8_t reg, uint8_t val)
{
    return i2cBusWriteReg(d, Y700_FSA4480_ADDR, reg, val);
}

/* ---- NXP PTN3222 @ 0x4F eUSB2 Repeater Tuning & SM8750 DWC3 Host Quirks ---- */
static BOOLEAN dwc3GlueClocked(DeviceContext *d)
{
    if (!d->gccUsb || !d->dwc3) return FALSE;
    uint32_t gdsc = READ_REGISTER_ULONG(d->gccUsb + (0x04u / 4u));
    uint32_t bcr  = READ_REGISTER_ULONG(d->gccUsb + (0x00u / 4u));
    if (((gdsc & 0x80000000u) == 0) || ((gdsc & 1u) != 0) || ((bcr & 1u) != 0)) {
        return FALSE;
    }
    uint32_t r18 = READ_REGISTER_ULONG(d->gccUsb + (0x18u / 4u)); /* MASTER */
    uint32_t r28 = READ_REGISTER_ULONG(d->gccUsb + (0x28u / 4u)); /* SLEEP */
    uint32_t r2c = READ_REGISTER_ULONG(d->gccUsb + (0x2cu / 4u)); /* MOCK_UTMI */
    uint32_t r8c = READ_REGISTER_ULONG(d->gccUsb + (0x8cu / 4u)); /* CFG_NOC */
    uint32_t r90 = READ_REGISTER_ULONG(d->gccUsb + (0x90u / 4u)); /* AGGRE */
    return (((r18 | r28 | r2c | r8c | r90) & 0x80000000u) == 0);
}

/* Apply Lenovo TB322FU stock UsbConfigDxe.efi (Usb30InitCommon + Usb30InitHost)
 * DWC_usb31 2.00a Host-mode quirks whenever DWC3 is clocked and in Host role. */
static void syncDwc3HostQuirks(DeviceContext *d, BOOLEAN forceWrite)
{
    if (!dwc3GlueClocked(d)) {
        d->dwc3HostOk = 0;
        return;
    }
    volatile ULONG *c = d->dwc3;
    uint32_t snps = READ_REGISTER_ULONG(c + (0xC120u / 4u));
    if ((snps >> 16) != 0x3331u && (snps >> 16) != 0x5533u && (snps >> 16) != 0x3332u) {
        d->dwc3HostOk = 0;
        return;
    }
    uint32_t gctl = READ_REGISTER_ULONG(c + (0xC110u / 4u));
    if (((gctl >> 12) & 3u) != 1u) {
        d->dwc3HostOk = 0;
        return;
    }

    BOOLEAN wrote = FALSE;

    /* 1. GSBUSCFG1 (0xC104) |= 0x1E00 (Usb30InitHost @ 0x6ba8) */
    uint32_t sb1 = READ_REGISTER_ULONG(c + (0xC104u / 4u));
    if (forceWrite || (sb1 & 0x00001E00u) != 0x00001E00u) {
        WRITE_REGISTER_ULONG(c + (0xC104u / 4u), sb1 | 0x00001E00u);
        wrote = TRUE;
    }
    /* 2. GRXTHRCFG (0xC10C) |= 0x04630000 (Usb30InitHost @ 0x6b98) */
    uint32_t rxt = READ_REGISTER_ULONG(c + (0xC10Cu / 4u));
    if (forceWrite || (rxt & 0x04630000u) != 0x04630000u) {
        WRITE_REGISTER_ULONG(c + (0xC10Cu / 4u), rxt | 0x04630000u);
        wrote = TRUE;
    }
    /* 3. GCTL (0xC110) |= 0x00000005 (DSBLCLKGTNG | U2EXIT_LFPS, STAR 4846132) */
    if (forceWrite || (gctl & 0x00000005u) != 0x00000005u) {
        WRITE_REGISTER_ULONG(c + (0xC110u / 4u), gctl | 0x00000005u);
        wrote = TRUE;
    }
    /* 4. GUCTL1 (0xC11C): match Lenovo TB322FU dwc3-msm.ko dwc3_otg_start_host (0x7414..0x7510):
     *    - IP_GAP_ADD_ON [23:21] = 1 (0x00200000)
     *    - RESUME_OPMODE_HS_HOST bit 10 (0x00000400, 'M31 eUSB2' quirk)
     *    - DEV_L1_EXIT_BY_HW bit 8 (0x00000100, set in host mode unless dwc3LpmMode == 1 nolpm) */
    uint32_t gu1 = READ_REGISTER_ULONG(c + (0xC11Cu / 4u));
    uint32_t gu1Bit8 = (d->dwc3LpmMode == 1u) ? 0u : 0x00000100u;
    uint32_t gu1Tgt = (gu1 & ~0x00E00100u) | 0x00200400u | gu1Bit8;
    if (forceWrite || gu1 != gu1Tgt) {
        WRITE_REGISTER_ULONG(c + (0xC11Cu / 4u), gu1Tgt);
        wrote = TRUE;
    }
    /* 5. GUCTL (0xC12C) |= BIT(14) HSTINAUTORETRY */
    uint32_t gu = READ_REGISTER_ULONG(c + (0xC12Cu / 4u));
    if (forceWrite || (gu & (1u << 14)) == 0) {
        WRITE_REGISTER_ULONG(c + (0xC12Cu / 4u), gu | (1u << 14));
        wrote = TRUE;
    }
    /* 6. GUSB2PHYCFG (0xC200): match Lenovo TB322FU dwc3-msm.ko dwc3_otg_start_host (0x73f4..0x7454):
     *    - Mode 0 (default): qcom,dis-sending-cm-l1-quirk -> set ENBLSLPM (bit 8, 0x100) | SUSPHY (bit 6, 0x40)
     *    - Mode 1 (nolpm):   clear both bit 8 & bit 6
     *    - Mode 2 (susphy):  set bit 6 (0x40), clear bit 8
     *    - Mode 3 (slpm):    set bit 8 (0x100), clear bit 6 */
    uint32_t u2 = READ_REGISTER_ULONG(c + (0xC200u / 4u));
    uint32_t u2Bits = (d->dwc3LpmMode == 0u) ? 0x140u :
                      (d->dwc3LpmMode == 2u) ? 0x040u :
                      (d->dwc3LpmMode == 3u) ? 0x100u : 0x000u;
    uint32_t u2Tgt = (u2 & ~0x140u) | u2Bits;
    if (forceWrite || u2 != u2Tgt) {
        WRITE_REGISTER_ULONG(c + (0xC200u / 4u), u2Tgt);
        wrote = TRUE;
    }
    /* 6b. GUCTL2 (0xC2C0) |= BIT(17) RST_ACTBITLATER (dwc3_otg_start_host @ 0x75b4) */
    uint32_t gu2 = READ_REGISTER_ULONG(c + (0xC2C0u / 4u));
    if (forceWrite || (gu2 & 0x00020000u) == 0) {
        WRITE_REGISTER_ULONG(c + (0xC2C0u / 4u), gu2 | 0x00020000u);
        wrote = TRUE;
    }
    /* 7. GUCTL3 (0xC60C) |= BIT(16) USB20_RETRY_DISABLE (Usb30InitHost @ 0x6bb4 & dwc3_otg_start_host @ 0x74ac) */
    uint32_t gu3 = READ_REGISTER_ULONG(c + (0xC60Cu / 4u));
    if (forceWrite || (gu3 & 0x00010000u) == 0) {
        WRITE_REGISTER_ULONG(c + (0xC60Cu / 4u), gu3 | 0x00010000u);
        wrote = TRUE;
    }
    /* 8. eUSB2 link timing reg (0xD010): [7:0]=5, [23:16]=6 (Usb30InitCommon @ 0x6a2c & dwc3_otg_start_host @ 0x7600) */
    uint32_t d010 = READ_REGISTER_ULONG(c + (0xD010u / 4u));
    uint32_t d010Tgt = (d010 & ~0x00FF00FFu) | 0x00060005u;
    if (forceWrite || d010 != d010Tgt) {
        WRITE_REGISTER_ULONG(c + (0xD010u / 4u), d010Tgt);
        wrote = TRUE;
    }
    KeMemoryBarrier();

    if (wrote) {
        d->dwc3HostTunes++;
    }
    d->dwc3HostOk  = 1;
    d->dwc3Portsc1 = READ_REGISTER_ULONG(c + (0x0430u / 4u));
    d->dwc3Portsc2 = READ_REGISTER_ULONG(c + (0x0440u / 4u));
    d->dwc3Guctl1  = READ_REGISTER_ULONG(c + (0xC11Cu / 4u));
    d->dwc3Guctl2  = READ_REGISTER_ULONG(c + (0xC2C0u / 4u));
    d->dwc3Guctl3  = READ_REGISTER_ULONG(c + (0xC60Cu / 4u));
    d->dwc3Usb2Cfg = READ_REGISTER_ULONG(c + (0xC200u / 4u));
    d->dwc3D010    = READ_REGISTER_ULONG(c + (0xD010u / 4u));
}

/* Re-apply Lenovo TB322FU stock live.dts param-override-seq-c1/c2 (0x06=0x40,
 * 0x07=0x22, 0x08=0x65, 0x0A=0x03) and LINK_CONTROL_1 (0x02 = 0x00 auto) on NXP PTN3222 @ 0x4F
 * whenever ADSP releases pm8550ve_gpios 6 reset for an attached USB peripheral. */
static void syncPtn3222Repeater(DeviceContext *d, BOOLEAN isOtgProvider, BOOLEAN forceWrite)
{
    UNREFERENCED_PARAMETER(isOtgProvider);
    uint8_t r02 = 0, r08 = 0, r0a = 0, r0f = 0, r10 = 0;
    if (!i2cBusReadReg(d, Y700_PTN3222_ADDR, 0x08u, &r08) ||
        !i2cBusReadReg(d, Y700_PTN3222_ADDR, 0x0Au, &r0a) ||
        !i2cBusReadReg(d, Y700_PTN3222_ADDR, 0x02u, &r02)) {
        d->eusbPtnOk = 0;
        return;
    }

    uint8_t want02 = (d->eusbPtnMode == 1u) ? d->eusbPtnManual02 : 0x00u;
    if (forceWrite || r08 != 0x65u || r0a != 0x03u || r02 != want02) {
        (void)i2cBusWriteReg(d, Y700_PTN3222_ADDR, 0x06u, 0x40u);
        (void)i2cBusWriteReg(d, Y700_PTN3222_ADDR, 0x07u, 0x22u);
        (void)i2cBusWriteReg(d, Y700_PTN3222_ADDR, 0x08u, 0x65u);
        (void)i2cBusWriteReg(d, Y700_PTN3222_ADDR, 0x0Au, 0x03u);
        if (r02 != want02 || forceWrite) {
            (void)i2cBusWriteReg(d, Y700_PTN3222_ADDR, 0x02u, want02);
        }
        (void)i2cBusReadReg(d, Y700_PTN3222_ADDR, 0x02u, &r02);
        (void)i2cBusReadReg(d, Y700_PTN3222_ADDR, 0x08u, &r08);
        (void)i2cBusReadReg(d, Y700_PTN3222_ADDR, 0x0Au, &r0a);
        d->eusbTunes++;
    }
    (void)i2cBusReadReg(d, Y700_PTN3222_ADDR, 0x0Fu, &r0f);
    (void)i2cBusReadReg(d, Y700_PTN3222_ADDR, 0x10u, &r10);

    d->eusbPtnOk = 1;
    d->eusbPtn02 = r02;
    d->eusbPtn08 = r08;
    d->eusbPtn0A = r0a;
    d->eusbPtn0F = r0f;
    d->eusbPtn10 = r10;
}

static void m31Rmw(volatile ULONG *m, uint32_t off, uint32_t mask, uint32_t valBits)
{
    uint32_t v = READ_REGISTER_ULONG(m + (off / 4u));
    WRITE_REGISTER_ULONG(m + (off / 4u), (v & ~mask) | (valBits & mask));
}

/* Re-initialize SM8750 M31 eUSB2 HS PHY (0x088E3000) + TCSR_USB2_CLKREF_EN (0x0F206008)
 * whenever Windows qcpep8750.sys pulses gcc_qusb2phy_prim_bcr (0x00112000) and leaves
 * M31 at raw power-on reset defaults (FSEL=0 instead of 38.4MHz FSEL=6, XCFGI_71_64=0,
 * COMMON_CTRL_OVERRIDE_EN=0, UTMI_CTRL0.POR=1). */
static void syncM31HsPhy(DeviceContext *d, BOOLEAN forceWrite)
{
    if (!d->m31Phy || !d->gccQusb2 || !dwc3GlueClocked(d)) {
        d->m31Ok = 0;
        return;
    }
    uint32_t bcr = READ_REGISTER_ULONG(d->gccQusb2 + 0);
    d->qusb2Bcr = (uint8_t)(bcr & 0xFFu);
    if ((bcr & 1u) != 0) {
        d->m31Ok = 0;
        return;
    }
    if (d->tcsrUsb2) {
        uint32_t t08 = READ_REGISTER_ULONG(d->tcsrUsb2 + (0x08u / 4u));
        if ((t08 & 1u) == 0 || forceWrite) {
            WRITE_REGISTER_ULONG(d->tcsrUsb2 + (0x08u / 4u), t08 | 1u);
            WRITE_REGISTER_ULONG(d->tcsrUsb2 + 0, 0x307Fu);
            KeMemoryBarrier();
            KeStallExecutionProcessor(10);
            t08 = READ_REGISTER_ULONG(d->tcsrUsb2 + (0x08u / 4u));
        }
        d->tcsrUsb2En = (uint8_t)(t08 & 0xFFu);
    }

    volatile ULONG *m = d->m31Phy;
    uint32_t r00 = READ_REGISTER_ULONG(m + 0);
    d->m31R00 = r00;
    if (r00 == 0xFFFFFFFFu) {
        d->m31Ok = 0;
        return;
    }

    uint32_t r3c  = READ_REGISTER_ULONG(m + (0x03Cu / 4u));
    uint32_t r50  = READ_REGISTER_ULONG(m + (0x050u / 4u));
    uint32_t r54  = READ_REGISTER_ULONG(m + (0x054u / 4u));
    uint32_t r64  = READ_REGISTER_ULONG(m + (0x064u / 4u));
    uint32_t rb8  = READ_REGISTER_ULONG(m + (0x0B8u / 4u));
    uint32_t r17c = READ_REGISTER_ULONG(m + (0x17Cu / 4u));

    BOOLEAN needsInit = forceWrite ||
                        ((r3c & 1u) == 0) ||
                        ((r50 & 2u) != 0) ||
                        ((r54 & 0x72u) != 0x62u) ||
                        ((rb8 & 1u) == 0) ||
                        ((r17c & 0xFu) != 7u);

    if (needsInit) {
        /* Never pulse M31 POR on automatic poll while a USB2 device is connected or enabled (CCS|PED) */
        uint32_t p1 = READ_REGISTER_ULONG(d->dwc3 + (0x0430u / 4u));
        if (!forceWrite && ((p1 & 0x03u) != 0)) {
            needsInit = FALSE;
        }
    }

    if (needsInit) {
        if (d->m31Mode == 1u) {
            /* Mode 1: Lenovo UsbConfigDxe.efi (0x9ce8) sequence */
            WRITE_REGISTER_ULONG(m + (0x094u / 4u), 0x02u);
            WRITE_REGISTER_ULONG(m + (0x050u / 4u), 0x02u);
            KeMemoryBarrier();
            KeStallExecutionProcessor(15);
            WRITE_REGISTER_ULONG(m + (0x154u / 4u), 0x01u);
            WRITE_REGISTER_ULONG(m + (0x0B8u / 4u), 0x01u);
            WRITE_REGISTER_ULONG(m + (0x054u / 4u), 0x69u);
            WRITE_REGISTER_ULONG(m + (0x16Cu / 4u), 0x00u);
            WRITE_REGISTER_ULONG(m + (0x17Cu / 4u), 0x07u);
            WRITE_REGISTER_ULONG(m + (0x168u / 4u), 0x00u);
            WRITE_REGISTER_ULONG(m + (0x15Cu / 4u), 0x00u);
            WRITE_REGISTER_ULONG(m + (0x064u / 4u), 0x0Fu);
            WRITE_REGISTER_ULONG(m + (0x064u / 4u), 0x0Fu);
            WRITE_REGISTER_ULONG(m + (0x03Cu / 4u), 0x01u);
            WRITE_REGISTER_ULONG(m + (0x054u / 4u), 0x6Bu);
            WRITE_REGISTER_ULONG(m + (0x054u / 4u), 0x6Bu);
            WRITE_REGISTER_ULONG(m + (0x050u / 4u), 0x00u);
            WRITE_REGISTER_ULONG(m + (0x064u / 4u), 0x07u);
            WRITE_REGISTER_ULONG(m + (0x094u / 4u), 0x00u);
        } else {
            /* Mode 0 (default): Lenovo TB322FU Android phy-msm-m31-eusb2.ko bitmasked RMW sequence
             * (preserves upper factory strap bits 0x7E400040 in M31[0x050] UTMI_CTRL0!) */
            m31Rmw(m, 0x094u, 0x02u, 0x02u);
            m31Rmw(m, 0x050u, 0x02u, 0x02u);
            KeMemoryBarrier();
            KeStallExecutionProcessor(15);
            m31Rmw(m, 0x0B8u, 0x01u, 0x01u);
            m31Rmw(m, 0x054u, 0x70u, 0x60u); /* FSEL = 6 (38.4 MHz refclk) */
            m31Rmw(m, 0x16Cu, 0x0Cu, 0x00u);
            m31Rmw(m, 0x17Cu, 0x0Fu, 0x07u); /* XCFGI_71_64 = 7 */
            m31Rmw(m, 0x168u, 0x07u, 0x00u);
            m31Rmw(m, 0x15Cu, 0x03u, 0x00u);
            m31Rmw(m, 0x064u, 0x08u, 0x08u);
            m31Rmw(m, 0x064u, 0x04u, 0x04u);
            m31Rmw(m, 0x03Cu, 0x01u, 0x01u); /* COMMON_CTRL_OVERRIDE_EN = 1 */
            m31Rmw(m, 0x054u, 0x02u, 0x02u); /* USB2_SUSPEND_N = 1 */
            m31Rmw(m, 0x054u, 0x04u, 0x00u);
            m31Rmw(m, 0x050u, 0x02u, 0x00u); /* Release POR = 0 -> eUSB2 CM.Port_Cfg handshake */
            m31Rmw(m, 0x064u, 0x08u, 0x00u);
            m31Rmw(m, 0x094u, 0x02u, 0x00u);
        }
        KeMemoryBarrier();
        KeStallExecutionProcessor(25);
        d->m31Inits++;

        r3c  = READ_REGISTER_ULONG(m + (0x03Cu / 4u));
        r50  = READ_REGISTER_ULONG(m + (0x050u / 4u));
        r54  = READ_REGISTER_ULONG(m + (0x054u / 4u));
        r64  = READ_REGISTER_ULONG(m + (0x064u / 4u));
        rb8  = READ_REGISTER_ULONG(m + (0x0B8u / 4u));
        r17c = READ_REGISTER_ULONG(m + (0x17Cu / 4u));
    }

    d->m31R3c  = r3c;
    d->m31R50  = r50;
    d->m31R54  = r54;
    d->m31R64  = r64;
    d->m31RB8  = rb8;
    d->m31R17c = r17c;
    d->m31Ok   = (((r3c & 1u) != 0) && ((r50 & 2u) == 0) && ((r54 & 0x70u) == 0x60u) && ((r17c & 0xFu) == 7u)) ? 1 : 0;
}

/* Ensure C2 (Short Edge) FSA4480_SUB @ 0x42 has USB2 D+/D- switches closed (0x05=0x18, 0x04=0x98),
 * matching Lenovo TB322FU fsa4480-sub-i2c.ko fsa4480_sub_probe (0xcd8..0xd74). */
static void fsa4480SubEnsureUsb(DeviceContext *d, BOOLEAN forceReset)
{
    uint8_t id = 0, en = 0, sel = 0;
    if (!i2cBusReadReg(d, Y700_FSA4480_SUB_ADDR, 0x00u, &id) ||
        !i2cBusReadReg(d, Y700_FSA4480_SUB_ADDR, 0x04u, &en) ||
        !i2cBusReadReg(d, Y700_FSA4480_SUB_ADDR, 0x05u, &sel)) {
        d->subFsaOk = 0;
        return;
    }
    if (forceReset || !d->subFsaInited) {
        if (forceReset) {
            (void)i2cBusWriteReg(d, Y700_FSA4480_SUB_ADDR, 0x1Eu, 0x01u);
            KeStallExecutionProcessor(100);
        }
        for (uint8_t r = 0x08u; r <= 0x0Fu; r++) {
            (void)i2cBusWriteReg(d, Y700_FSA4480_SUB_ADDR, r, 0x00u);
        }
        (void)i2cBusWriteReg(d, Y700_FSA4480_SUB_ADDR, 0x10u, 0x09u);
        if (id == 0xF1u) {
            (void)i2cBusWriteReg(d, Y700_FSA4480_SUB_ADDR, 0x1Cu, 0x00u);
        }
        d->subFsaInited = TRUE;
    }
    if (forceReset || sel != 0x18u || (en & 0x98u) != 0x98u) {
        (void)i2cBusWriteReg(d, Y700_FSA4480_SUB_ADDR, 0x04u, 0x80u);
        (void)i2cBusWriteReg(d, Y700_FSA4480_SUB_ADDR, 0x05u, 0x18u);
        KeStallExecutionProcessor(50);
        (void)i2cBusWriteReg(d, Y700_FSA4480_SUB_ADDR, 0x04u, 0x98u);
        (void)i2cBusReadReg(d, Y700_FSA4480_SUB_ADDR, 0x04u, &en);
        (void)i2cBusReadReg(d, Y700_FSA4480_SUB_ADDR, 0x05u, &sel);
    }
    d->subFsaOk  = 1;
    d->subFsaId  = id;
    d->subFsaEn  = en;
    d->subFsaSel = sel;
}

static void fsa4480Probe(DeviceContext *d)
{
    uint8_t id = 0, en = 0, sel = 0, st07 = 0, fn12 = 0;
    if (fsa4480ReadReg(d, 0x00u, &id) &&
        fsa4480ReadReg(d, 0x04u, &en) &&
        fsa4480ReadReg(d, 0x05u, &sel)) {
        (void)fsa4480ReadReg(d, 0x07u, &st07);
        (void)fsa4480ReadReg(d, 0x12u, &fn12);
        d->dpFsaOk    = 1;
        d->dpFsaId    = id;
        d->dpFsaEn    = en;
        d->dpFsaSel   = sel;
        d->dpFsaSt07  = st07;
        d->dpFsaFn12  = fn12;
        d->dpFsaValid = TRUE;
    } else {
        d->dpFsaOk = 0;
    }
}

static void fsa4480Configure(DeviceContext *d, uint8_t mode, uint8_t orient)
{
    BOOLEAN isDp = ((mode & 0xFEu) == 2u);
    uint8_t targetEn  = isDp ? 0xF8u : 0x98u;
    uint8_t targetSel = (isDp && orient == 1u) ? 0x78u : 0x18u;

    if (d->dpFsaValid && d->dpFsaSel == targetSel && d->dpFsaEn == targetEn) {
        return;
    }
    uint8_t curEn = d->dpFsaValid ? d->dpFsaEn : 0x98u;
    (void)fsa4480ReadReg(d, 0x04u, &curEn);
    if (curEn & 0x60u) {
        (void)fsa4480WriteReg(d, 0x04u, (uint8_t)(curEn & ~0x60u));
        KeStallExecutionProcessor(35);
    }
    BOOLEAN okSel = fsa4480WriteReg(d, 0x05u, targetSel);
    BOOLEAN okEn  = fsa4480WriteReg(d, 0x04u, targetEn);
    if (targetEn & 0x60u) {
        KeStallExecutionProcessor(15);
    }
    if (okSel && okEn) {
        d->dpFsaOk    = 1;
        d->dpFsaSel   = targetSel;
        d->dpFsaEn    = targetEn;
        d->dpFsaValid = TRUE;
    } else {
        d->dpFsaOk = 0;
    }
}

/* ---- SM8750 GCC USB30 Clock Check + QSCRATCH USB2-Only Clock + QMP Combo PHY ---- */
static BOOLEAN dpUsb3ClksOk(DeviceContext *d)
{
    if (!d->gccUsb) {
        d->dpGccClksOk = 0;
        return FALSE;
    }
    uint32_t r18 = READ_REGISTER_ULONG(d->gccUsb + (0x18u / 4u));
    uint32_t r68 = READ_REGISTER_ULONG(d->gccUsb + (0x68u / 4u));
    uint32_t r8c = READ_REGISTER_ULONG(d->gccUsb + (0x8cu / 4u));
    BOOLEAN ok = (((r18 | r68 | r8c) & 0x80000000u) == 0);
    d->dpGccClksOk = ok ? 1 : 0;
    return ok;
}

static void dpSetUsb2OnlyClock(DeviceContext *d, BOOLEAN usb2Only)
{
    if (!d->qsDp || !d->gccUsb) {
        d->dpUsbClkStatus = (int32_t)STATUS_DEVICE_NOT_READY;
        return;
    }
    uint32_t gdsc = READ_REGISTER_ULONG(d->gccUsb + (0x04u / 4u));
    uint32_t gctl = READ_REGISTER_ULONG(d->gccUsb + (0x00u / 4u));
    if (((gdsc & 0x80000000u) == 0) || ((gctl & 1u) != 0)) {
        d->dpUsbClkStatus = (int32_t)STATUS_DEVICE_NOT_READY;
        return;
    }
    uint32_t r18 = READ_REGISTER_ULONG(d->gccUsb + (0x18u / 4u));
    uint32_t r8c = READ_REGISTER_ULONG(d->gccUsb + (0x8cu / 4u));
    uint32_t rx  = READ_REGISTER_ULONG(d->gccUsb + ((usb2Only ? 0x2cu : 0x6cu) / 4u));
    if (((r18 | r8c | rx) & 0x80000000u) != 0) {
        d->dpUsbClkStatus = (int32_t)STATUS_DEVICE_NOT_READY;
        return;
    }

    uint32_t target = usb2Only ? 0x9u : 0x0u;
    uint32_t cur = READ_REGISTER_ULONG(d->qsDp + (0x08u / 4u));
    d->dpUsbClkBefore = cur;
    d->dpUsbClkAfter  = cur;
    if ((cur & 0x109u) == target) {
        d->dpUsbClkStatus = STATUS_SUCCESS;
        return;
    }
    if (cur & 0x100u) {
        d->dpUsbClkStatus = (int32_t)STATUS_DEVICE_NOT_READY;
        return;
    }
    WRITE_REGISTER_ULONG(d->qsDp + (0x08u / 4u), cur | 0x100u);
    (void)READ_REGISTER_ULONG(d->qsDp + (0x08u / 4u));
    KeMemoryBarrier();
    KeStallExecutionProcessor(100);

    cur = READ_REGISTER_ULONG(d->qsDp + (0x08u / 4u));
    WRITE_REGISTER_ULONG(d->qsDp + (0x08u / 4u), (cur & ~0x9u) | target);
    (void)READ_REGISTER_ULONG(d->qsDp + (0x08u / 4u));
    KeMemoryBarrier();
    KeStallExecutionProcessor(100);

    cur = READ_REGISTER_ULONG(d->qsDp + (0x08u / 4u));
    WRITE_REGISTER_ULONG(d->qsDp + (0x08u / 4u), cur & ~0x100u);
    cur = READ_REGISTER_ULONG(d->qsDp + (0x08u / 4u));
    KeMemoryBarrier();

    d->dpUsbClkAfter = cur;
    d->dpUsbClkSwitches++;
    d->dpUsbClkStatus = ((cur & 0x109u) == target) ? STATUS_SUCCESS : (int32_t)STATUS_UNSUCCESSFUL;
}

static void dpSwitchQmp(DeviceContext *d, uint8_t mode, uint8_t orient)
{
    if (mode == 0 || orient > 1u || !d->qmpPhy) return;
    if (!dpUsb3ClksOk(d)) {
        d->dpQmpResult = 0xE0000002u;
        return;
    }
    volatile ULONG *qmp = d->qmpPhy;
    uint32_t typecTgt = (orient == 1u) ? 3u : 2u;
    uint32_t curTypecReg = READ_REGISTER_ULONG(qmp + (0x10u / 4u));
    uint32_t curModeReg  = READ_REGISTER_ULONG(qmp + (0x00u / 4u));
    uint32_t curTypec = curTypecReg & 3u;
    uint32_t curMode  = curModeReg & 3u;
    d->dpQmpTypec   = curTypec;
    d->dpQmpPhyMode = curMode;

    if (mode == 2u) {
        if (curTypec == typecTgt && curMode == 2u) {
            dpSetUsb2OnlyClock(d, TRUE);
            d->dpQmpResult = 0;
            return;
        }
        if (d->dpPort0State != 0) {
            d->dpQmpResult = 0xE0000003u;
            return;
        }
        dpSetUsb2OnlyClock(d, TRUE);
        WRITE_REGISTER_ULONG(qmp + (0x08u / 4u), READ_REGISTER_ULONG(qmp + (0x08u / 4u)) | 1u);
        curTypecReg = READ_REGISTER_ULONG(qmp + (0x10u / 4u));
        WRITE_REGISTER_ULONG(qmp + (0x10u / 4u), (curTypecReg & ~3u) | typecTgt);
        WRITE_REGISTER_ULONG(qmp + (0x00u / 4u), (curModeReg & ~3u) | 2u);
        WRITE_REGISTER_ULONG(qmp + (0x1cu / 4u), READ_REGISTER_ULONG(qmp + (0x1cu / 4u)) & ~3u);
        WRITE_REGISTER_ULONG(qmp + (0x0cu / 4u), READ_REGISTER_ULONG(qmp + (0x0cu / 4u)) & ~3u);
        WRITE_REGISTER_ULONG(qmp + (0x04u / 4u), READ_REGISTER_ULONG(qmp + (0x04u / 4u)) & ~1u);
        KeMemoryBarrier();

        d->dpQmpSwitches++;
        d->dpQmpTypec   = READ_REGISTER_ULONG(qmp + (0x10u / 4u)) & 3u;
        d->dpQmpPhyMode = READ_REGISTER_ULONG(qmp + (0x00u / 4u)) & 3u;
        d->dpQmpResult  = (d->dpQmpPhyMode == 2u && d->dpQmpTypec == typecTgt) ? 1u : 0xEEu;
        return;
    }

    uint32_t tgtMode = (mode == 3u) ? 3u : 1u;
    if (curTypec == typecTgt && (curMode & 1u)) {
        if (mode == 3u && curMode != 3u) {
            WRITE_REGISTER_ULONG(qmp + (0x08u / 4u), READ_REGISTER_ULONG(qmp + (0x08u / 4u)) | 1u);
            WRITE_REGISTER_ULONG(qmp + (0x00u / 4u), curModeReg | 3u);
            WRITE_REGISTER_ULONG(qmp + (0x1cu / 4u), READ_REGISTER_ULONG(qmp + (0x1cu / 4u)) & ~3u);
            WRITE_REGISTER_ULONG(qmp + (0x0cu / 4u), READ_REGISTER_ULONG(qmp + (0x0cu / 4u)) & ~3u);
            WRITE_REGISTER_ULONG(qmp + (0x04u / 4u), READ_REGISTER_ULONG(qmp + (0x04u / 4u)) & ~1u);
            KeMemoryBarrier();
        } else if (mode != 3u && curMode == 3u) {
            WRITE_REGISTER_ULONG(qmp + (0x00u / 4u), curModeReg & ~2u);
            KeMemoryBarrier();
        }
        curMode = READ_REGISTER_ULONG(qmp + (0x00u / 4u)) & 3u;
        d->dpQmpPhyMode = curMode;
        if (curMode == tgtMode && ((READ_REGISTER_ULONG(qmp + (0x1e14u / 4u)) & 0x40u) == 0)) {
            dpSetUsb2OnlyClock(d, FALSE);
        }
        d->dpQmpResult = 0;
        return;
    }

    /* Full SM8750 QMP USB3/DP PHY re-initialization sequence (orientation or mode transition).
     * Switch DWC3 to UTMI (USB2-only) clock BEFORE resetting QMP PHY so stopping PIPE3_CLK
     * never glitches or hangs DWC3 xHCI USB2 port connect detection! */
    dpSetUsb2OnlyClock(d, TRUE);
    WRITE_REGISTER_ULONG(qmp + (0x1e44u / 4u), 0u);
    WRITE_REGISTER_ULONG(qmp + (0x1e00u / 4u), 1u);
    WRITE_REGISTER_ULONG(qmp + (0x04u / 4u),   1u);
    WRITE_REGISTER_ULONG(qmp + (0x08u / 4u),   0u);
    KeMemoryBarrier();
    KeStallExecutionProcessor(10);

    curTypecReg = READ_REGISTER_ULONG(qmp + (0x10u / 4u));
    WRITE_REGISTER_ULONG(qmp + (0x10u / 4u), (curTypecReg & ~3u) | typecTgt);
    WRITE_REGISTER_ULONG(qmp + (0x00u / 4u), tgtMode);
    WRITE_REGISTER_ULONG(qmp + (0x08u / 4u), 1u);
    WRITE_REGISTER_ULONG(qmp + (0x1e40u / 4u), 1u);
    KeMemoryBarrier();

    for (unsigned i = 0; i < 48u; i++) {
        WRITE_REGISTER_ULONG(qmp + ((0x1000u + kQmpComInit[i].off) / 4u), kQmpComInit[i].val);
    }
    /* TXA (+0x1400) & TXB (+0x1800) */
    static const QmpRegInit kTxInit[10] = {
        {0x34,0x00},{0x38,0x00},{0x3c,0x1f},{0x40,0x09},{0x84,0xf5},
        {0x8c,0x11},{0x90,0x31},{0x94,0x5f},{0xa4,0x12},{0xe4,0x21}
    };
    for (unsigned i = 0; i < 10u; i++) {
        WRITE_REGISTER_ULONG(qmp + ((0x1400u + kTxInit[i].off) / 4u), kTxInit[i].val);
        WRITE_REGISTER_ULONG(qmp + ((0x1800u + kTxInit[i].off) / 4u), (kTxInit[i].off == 0xe4u) ? 0x05u : kTxInit[i].val);
    }
    for (unsigned i = 0; i < 40u; i++) {
        WRITE_REGISTER_ULONG(qmp + ((0x1600u + kQmpRxInit[i].off) / 4u), kQmpRxInit[i].val);
        WRITE_REGISTER_ULONG(qmp + ((0x1a00u + kQmpRxInit[i].off) / 4u), kQmpRxInit[i].val);
    }
    static const QmpRegInit kPcsInit[18] = {
        {0x1ec4,0xc4},{0x1ec8,0x89},{0x1ecc,0x20},{0x1ed8,0x13},{0x1edc,0x21},
        {0x1f88,0x55},{0x1f90,0xe7},{0x1f94,0x03},{0x1fb0,0x0a},{0x1fc0,0x88},
        {0x1fc4,0x13},{0x1fd0,0x0c},{0x1fdc,0x4b},{0x1fec,0x10},{0x2118,0xf8},
        {0x213c,0x07},{0x2140,0x40},{0x2144,0x00}
    };
    for (unsigned i = 0; i < 18u; i++) {
        WRITE_REGISTER_ULONG(qmp + (kPcsInit[i].off / 4u), kPcsInit[i].val);
    }
    KeMemoryBarrier();
    KeStallExecutionProcessor(100);

    WRITE_REGISTER_ULONG(qmp + (0x04u / 4u),   0u);
    WRITE_REGISTER_ULONG(qmp + (0x1e00u / 4u), 0u);
    WRITE_REGISTER_ULONG(qmp + (0x1e44u / 4u), 3u);
    KeMemoryBarrier();
    KeStallExecutionProcessor(100);

    uint32_t pcs = 0x40u;
    BOOLEAN ready = FALSE;
    for (unsigned tries = 0; tries < 102u; tries++) {
        pcs = READ_REGISTER_ULONG(qmp + (0x1e14u / 4u));
        KeMemoryBarrier();
        if ((pcs & 0x40u) == 0) {
            ready = TRUE;
            break;
        }
        KeStallExecutionProcessor(100);
    }

    d->dpQmpSwitches++;
    d->dpQmpPcsStatus = pcs;
    d->dpQmpTypec     = READ_REGISTER_ULONG(qmp + (0x10u / 4u)) & 3u;
    d->dpQmpPhyMode   = READ_REGISTER_ULONG(qmp + (0x00u / 4u)) & 3u;
    d->dpQmpResult    = ready ? 1u : 0xEEu;
    if (ready && d->dpQmpPhyMode == tgtMode) {
        dpSetUsb2OnlyClock(d, FALSE);
    }
}

/* ---- QCDX Type-C DP HPD Interface Ref/Deref & Notification ---- */
static void onQcdxIfRef(PVOID ctx)
{
    DeviceContext *d = (DeviceContext *)ctx;
    if (!d) return;
    WdfSpinLockAcquire(d->dpLock);
    d->dpQcdxRefCount++;
    WdfSpinLockRelease(d->dpLock);
}

static void onQcdxIfDeref(PVOID ctx)
{
    DeviceContext *d = (DeviceContext *)ctx;
    if (!d) return;
    WdfSpinLockAcquire(d->dpLock);
    if (d->dpQcdxRefCount > 0) {
        d->dpQcdxRefCount--;
        if (d->dpQcdxRefCount == 0) {
            d->dpQcdxActive    = FALSE;
            d->dpQcdxCtx       = NULL;
            d->dpQcdxHpdEvent  = NULL;
            d->dpQcdxHpdIrq    = NULL;
            d->dpLastSentState = 0;
        }
    }
    WdfSpinLockRelease(d->dpLock);
}

static void dpNotifyQcdx(DeviceContext *d, ULONG newState, ULONG newAltMode, BOOLEAN irqFlag)
{
    PVOID qctx = NULL;
    PFN_QCDX_HPD_EVENT evFn = NULL;
    PFN_QCDX_HPD_IRQ   irqFn = NULL;
    BOOLEAN sendEv = FALSE;
    BOOLEAN sendIrq = FALSE;

    WdfSpinLockAcquire(d->dpLock);
    d->dpPort0State   = newState;
    d->dpPort0AltMode = newAltMode;
    if (d->dpQcdxActive && d->dpQcdxHpdEvent) {
        qctx  = d->dpQcdxCtx;
        evFn  = d->dpQcdxHpdEvent;
        irqFn = d->dpQcdxHpdIrq;
        if (newState != d->dpLastSentState) {
            d->dpLastSentState = newState;
            sendEv = TRUE;
        }
        if (irqFlag && newState != 0 && irqFn) {
            sendIrq = TRUE;
        }
    }
    WdfSpinLockRelease(d->dpLock);

    if (sendEv && evFn) {
        d->dpQcdxEventStatus = (int32_t)evFn(qctx, 0u, newState);
    }
    if (sendIrq && irqFn) {
        d->dpQcdxIrqStatus = (int32_t)irqFn(qctx, 0u, 1u);
    }
}

static void dpHandlePan(DeviceContext *d, uint8_t orient, uint8_t mode, uint8_t dpByte)
{
    uint8_t pin = dpByte & 0x3Fu;
    uint8_t hpd = (dpByte >> 6) & 1u;
    uint8_t irq = (dpByte >> 7) & 1u;

    d->dpLastOrient = orient;
    d->dpLastMode   = mode;
    d->dpLastDpByte = dpByte;

    if ((mode & 0xFEu) == 2u) {
        /* Pin assignment 1..6 (A..F) -> QMP mode: C(3)/E(5)=2 (4-lane DP), A/B/D/F=3 (USB3+DP) */
        if (pin >= 1u && pin <= 6u) {
            uint8_t qmpMode = (uint8_t)((0x0000030203020303ULL >> ((pin - 1u) * 8u)) & 0xFFu);
            if (hpd != 0) {
                if (orient > 1u) return;
                ULONG code = (ULONG)((orient == 1u ? 6u : 0u) + pin);
                if (d->dpPort0State != 0 && d->dpPort0State != code) {
                    /* Defer pin assignment change while HPD remains high */
                    return;
                }
                if (d->dpPort0State == 0) {
                    dpSwitchQmp(d, qmpMode, orient);
                    fsa4480Configure(d, qmpMode, orient);
                } else if (qmpMode == 2u) {
                    dpSetUsb2OnlyClock(d, TRUE);
                }
                dpNotifyQcdx(d, code, qmpMode, irq != 0);
            } else {
                if (qmpMode == 2u && d->dpPort0AltMode != 3u) {
                    dpSetUsb2OnlyClock(d, TRUE);
                } else if (qmpMode != 2u && orient <= 1u && d->dpPort0State == 0) {
                    /* Dock plugged in with USB3+DP (Pin D/F) but no monitor yet (hpd=0):
                     * align QMP PHY & FSA4480 orientation so USB 3.0 works on both sides. */
                    dpSwitchQmp(d, qmpMode, orient);
                    fsa4480Configure(d, qmpMode, orient);
                }
                dpNotifyQcdx(d, 0u, qmpMode, FALSE);
            }
        } else if (hpd == 0) {
            ULONG prevMode = d->dpPort0AltMode;
            dpNotifyQcdx(d, 0u, prevMode, FALSE);
        }
    } else if (mode <= 1u) {
        dpNotifyQcdx(d, 0u, mode, FALSE);
        fsa4480Configure(d, mode, orient);
        if (mode == 1u && orient <= 1u) {
            dpSwitchQmp(d, 1u, orient);
        }
    } else if (mode == 4u) {
        dpNotifyQcdx(d, 0u, 4u, FALSE);
    }
}

static void updateUsbMuxFromUcsi(DeviceContext *d)
{
    BOOLEAN c1Data = ((d->portValidMask & 1u) != 0) && ucsiPortHasData(d->portFlags[0]);
    BOOLEAN c2Data = ((d->portValidMask & 2u) != 0) && ucsiPortHasData(d->portFlags[1]);
    uint8_t activePort = d->usbMuxPort;

    if (d->usbMuxOverride == 1u || d->usbMuxOverride == 2u) {
        (void)applyGpio29Mux(d, d->usbMuxOverride);
        activePort = d->usbMuxOverride;
    } else if (c1Data) {
        /* Stock Lenovo TB322FU ucsi_qti_glink.ko priority: C1 wins if both have data,
         * C2 gets DWC3 when C2 has data and C1 has none (or only a pure wall charger). */
        (void)applyGpio29Mux(d, 1u);
        activePort = 1u;
    } else if (c2Data) {
        (void)applyGpio29Mux(d, 2u);
        activePort = 2u;
    }

    fsa4480SubEnsureUsb(d, FALSE);
    if (c1Data || c2Data || dwc3GlueClocked(d)) {
        uint32_t af = (activePort == 2u) ? d->portFlags[1] : d->portFlags[0];
        BOOLEAN isProv = (((af >> 19) & 1u) != 0) && (((af >> 20) & 1u) != 0);
        syncPtn3222Repeater(d, isProv, FALSE);
    } else {
        d->eusbPtnOk = 0;
    }
    /* Tune PTN3222 FIRST, then initialize M31 eUSB2 PHY (matching phy-msm-m31-eusb2.ko
     * so M31 POR release performs eUSB2 CM.Port_Cfg handshake with a tuned repeater) */
    syncM31HsPhy(d, FALSE);
    syncDwc3HostQuirks(d, FALSE);
    d->fastUsbSyncUntilMs = nowMs() + 1800ULL;
    publishUcsiSnapshot(d);
}

/* ---- Lenovo TB322FU Autonomous Charger & Dual-Port Supervision ---- */
static void evaluateAndSupervise(DeviceContext *d)
{
    Y700BattDiag next = getSnapshot(d);
    next.version        = Y700_BATT_DIAG_VERSION;
    next.glinkIfaceOk   = d->glinkApiReady ? 1 : 0;
    next.linkUp         = (uint8_t)InterlockedCompareExchange(&d->linkUp, 0, 0);
    next.chanOpen       = (d->chanHandle != NULL) ? 1 : 0;
    next.chanConnected  = (uint8_t)InterlockedCompareExchange(&d->chanConnected, 0, 0);
    next.notifyEnabled  = d->notifyEnabled ? 1 : 0;
    next.layout         = LAYOUT_LENOVO_HQ;
    next.validMask      = d->validMask;
    next.chargeLimitPct = d->chargeLimitPct;
    next.bypassMode     = d->bypassWanted ? 1 : 0;

    if (hasFld(d, FldCycles) && d->val[FldCycles] >= 0) {
        d->cycles = d->val[FldCycles];
        d->cyclesKnown = TRUE;
    }
    if (hasFld(d, FldDesign) && d->val[FldDesign] > 0) {
        d->designMah = (uint32_t)(d->val[FldDesign] / 1000);
    }
    if (hasFld(d, FldFull) && d->val[FldFull] > 0) {
        d->fullMah = (uint32_t)(d->val[FldFull] / 1000);
    }

    next.qualified = 1;
    next.cycles    = d->cyclesKnown ? d->cycles : 0;
    next.designMah = d->designMah ? d->designMah : 7600u;
    next.fullMah   = d->fullMah ? d->fullMah : next.designMah;

    if (hasFld(d, FldHqCpMaster))    next.cpMasterOk    = (d->val[FldHqCpMaster] != 0) ? 1 : 0;
    if (hasFld(d, FldHqCpSlave))     next.cpSlaveOk     = (d->val[FldHqCpSlave] != 0) ? 1 : 0;
    if (hasFld(d, FldQtiLimitEn))    next.qtiLimitEn    = (d->val[FldQtiLimitEn] != 0) ? 1 : 0;
    if (hasFld(d, FldHqInputSuspend)) next.hqInputActive = (d->val[FldHqInputSuspend] == 0) ? 1 : 0;
    if (hasFld(d, FldHqChgEn))       next.chgEnRead     = (uint32_t)d->val[FldHqChgEn];

    if (hasFld(d, FldUsbOnline))     next.usbOnline   = (d->val[FldUsbOnline] != 0) ? 1 : 0;
    if (hasFld(d, FldUsbVoltage))    next.vbusC1Mv    = (d->val[FldUsbVoltage] > 0) ? (uint32_t)(d->val[FldUsbVoltage] / 1000) : 0u;
    /* No verified side-port VBUS property exists; never synthesize one (the old
     * HQ_GET 38 "C2" value was a constant ~4480 that kept ACLine stuck online). */
    next.vbusC2Mv = 0u;
    next.vbusMv   = next.vbusC1Mv;

    if (hasFld(d, FldUsbCurrent))    next.ibusPmicMa  = d->val[FldUsbCurrent] / 1000;
    if (hasFld(d, FldHqIbusTotal)) {
        int32_t rawTot = d->val[FldHqIbusTotal];
        next.ibusTotalMa = (rawTot > 100000 || rawTot < -100000) ? (rawTot / 1000) : rawTot;
    }
    next.ibusMa = (next.ibusTotalMa > next.ibusPmicMa) ? next.ibusTotalMa : next.ibusPmicMa;

    if (hasFld(d, FldUsbInputLimit)) next.iclUa       = (uint32_t)d->val[FldUsbInputLimit];
    if (hasFld(d, FldUsbCurrentMax)) next.usbMaxUa    = (uint32_t)d->val[FldUsbCurrentMax];
    if (hasFld(d, FldUsbAdapter))    next.adapterType = (uint32_t)d->val[FldUsbAdapter];
    if (hasFld(d, FldUsbRealType))   next.realType    = (uint32_t)d->val[FldUsbRealType];

    if (hasFld(d, FldChargeLimit))    next.fccUaRead    = (uint32_t)d->val[FldChargeLimit];
    if (hasFld(d, FldChargeLimitMax)) next.fccMaxUaRead = (uint32_t)d->val[FldChargeLimitMax];
    if (hasFld(d, FldVoltMax) && d->val[FldVoltMax] > 0) {
        next.voltMaxMv = (d->val[FldVoltMax] > 100000) ? (d->val[FldVoltMax] / 1000) : d->val[FldVoltMax];
    }

    BOOLEAN coreOk = hasFld(d, FldCapacity) && hasFld(d, FldVoltage) && hasFld(d, FldStatus) &&
                     d->val[FldCapacity] >= 0 && d->val[FldCapacity] <= 10000 &&
                     d->val[FldVoltage] >= 2400000 && d->val[FldVoltage] <= 10000000;
    if (coreOk) {
        if (!next.valid) {
            next.tag = (next.tag + 1) ? (next.tag + 1) : 1;
        }
        next.valid     = 1;
        next.status    = (uint32_t)d->val[FldStatus];
        next.present   = hasFld(d, FldPresent) ? (uint32_t)d->val[FldPresent] : 1u;
        next.soc100    = (uint32_t)d->val[FldCapacity];
        next.voltageMv = d->val[FldVoltage] / 1000;
        if (hasFld(d, FldCurrent) && d->val[FldCurrent] != (-2147483647 - 1)) {
            /* Qualcomm QBG/MM8013 reports discharge positive in uA; negate so +charging */
            next.currentMa = -(d->val[FldCurrent] / 1000);
            next.rateMw    = (int32_t)(((int64_t)next.voltageMv * (int64_t)next.currentMa) / 1000LL);
        } else {
            next.currentMa = 0;
            next.rateMw    = 0;
        }
        if (hasFld(d, FldTemp)) {
            next.tempCentiC = d->val[FldTemp];
        }
    }

    if (coreOk && InterlockedCompareExchange(&d->chanConnected, 0, 0)) {
        BOOLEAN sourcePresent = (next.usbOnline != 0);
        BOOLEAN isSdpOrCdp    = (next.adapterType == 1u || next.adapterType == 3u);
        uint32_t wantChgEn    = d->bypassWanted ? 0u : 1u;
        uint8_t  wantLimitEn  = (d->chargeLimitPct >= 55u && d->chargeLimitPct <= 99u) ? 1u : 0u;

        /* 1. Initial sync / explicit rearm: clear any bogus 80% BAT_SET 24 limit,
         *    unsuspend USB input (HQ_SET 27 = 0), enable charging (HQ_SET 28 = wantChgEn),
         *    and release any stale HLOS ICL vote if on a wall charger! */
        if (!d->initSynced || d->needRearm) {
            queueChargeLimitConfig(d);
            queueSet(d, PBM_OP_HQ_SET, HQ_PROP_INPUT_SUSPEND,   0u);
            queueSet(d, PBM_OP_HQ_SET, HQ_PROP_CHARGING_ENABLE, wantChgEn);
            if (!isSdpOrCdp) {
                queueSet(d, PBM_OP_USB_SET, QTI_USB_PROP_ICL, 0xFFFFFFFFu);
                d->sdpIclApplied = FALSE;
                d->appliedIclUa  = 0;
            }
            d->bypassApplied = d->bypassWanted;
            d->initSynced    = TRUE;
            d->needRearm     = FALSE;
            next.rearms++;
        } else {
            /* 2. Sync user charge limit or fix mismatched ADSP BAT_GET 24 limit flag */
            if (!d->limitSynced || d->appliedLimitPct != d->chargeLimitPct ||
                (hasFld(d, FldQtiLimitEn) && next.qtiLimitEn != wantLimitEn && d->setQueued == 0 && !d->setInFlight)) {
                queueChargeLimitConfig(d);
            }

            /* 3. Sync Lenovo bypass / charging enable (HQ_SET 28) when plugged in or user toggled bypass */
            if (d->bypassApplied != d->bypassWanted ||
                (sourcePresent && hasFld(d, FldHqChgEn) && (next.chgEnRead ? 1u : 0u) != wantChgEn &&
                 d->setQueued == 0 && !d->setInFlight)) {
                queueSet(d, PBM_OP_HQ_SET, HQ_PROP_CHARGING_ENABLE, wantChgEn);
                d->bypassApplied = d->bypassWanted;
            }

            /* 4. Unsuspend USB input only if the cached INPUT_SUSPEND (HQ_GET 27) is 1 */
            if (sourcePresent && hasFld(d, FldHqInputSuspend) && next.hqInputActive == 0 &&
                d->setQueued == 0 && !d->setInFlight) {
                queueSet(d, PBM_OP_HQ_SET, HQ_PROP_INPUT_SUSPEND, 0u);
            }

            /* 5. PC USB SDP / CDP 100 mA -> 900 mA / 1500 mA input current lift ONLY for SDP/CDP!
             *    Never vote ICL on USB-PD / PPS / DCP / QC chargers so [LENOVO_ICM_CP] 68W
             *    autonomous PPS & SC8541 charge pump state machine runs completely unrestricted. */
            if (!sourcePresent) {
                if (d->plugOnline && d->sdpIclApplied) {
                    queueSet(d, PBM_OP_USB_SET, QTI_USB_PROP_ICL, 0xFFFFFFFFu);
                    d->sdpIclApplied = FALSE;
                    d->appliedIclUa  = 0;
                }
                d->plugOnline = FALSE;
            } else {
                if (!d->plugOnline) {
                    d->plugOnline = TRUE;
                    if (!isSdpOrCdp && d->sdpIclApplied) {
                        queueSet(d, PBM_OP_USB_SET, QTI_USB_PROP_ICL, 0xFFFFFFFFu);
                        d->sdpIclApplied = FALSE;
                        d->appliedIclUa  = 0;
                    }
                }
                if (isSdpOrCdp && !d->bypassWanted &&
                    next.iclUa > 0 && next.iclUa <= 150000u && next.usbMaxUa >= 500000u) {
                    uint32_t capUa = (next.adapterType == 1u) ? 900000u : 1500000u;
                    uint32_t tgtUa = (next.usbMaxUa < capUa) ? next.usbMaxUa : capUa;
                    if (!d->sdpIclApplied || d->appliedIclUa != tgtUa) {
                        queueSet(d, PBM_OP_USB_SET, QTI_USB_PROP_ICL, tgtUa);
                        d->appliedIclUa  = tgtUa;
                        d->sdpIclApplied = TRUE;
                    }
                } else if (!isSdpOrCdp && d->sdpIclApplied) {
                    queueSet(d, PBM_OP_USB_SET, QTI_USB_PROP_ICL, 0xFFFFFFFFu);
                    d->sdpIclApplied = FALSE;
                    d->appliedIclUa  = 0;
                }
            }
        }

        if (!sourcePresent) {
            next.cellPhase = CellOff;
        } else if (next.status == 4u) {
            next.cellPhase = CellFull;
        } else if (wantLimitEn && next.soc100 >= d->chargeLimitPct * 100u) {
            next.cellPhase = CellHeld;
        } else {
            next.cellPhase = CellNormal;
        }
        next.chgEnTarget  = wantChgEn;
        next.plugInitDone = d->initSynced ? 1 : 0;
    }

    {
        BOOLEAN c1Data = ((d->portValidMask & 1u) != 0) && ucsiPortHasData(d->portFlags[0]);
        BOOLEAN c2Data = ((d->portValidMask & 2u) != 0) && ucsiPortHasData(d->portFlags[1]);
        if (c1Data || c2Data) {
            uint32_t af = (d->usbMuxPort == 2u) ? d->portFlags[1] : d->portFlags[0];
            BOOLEAN isProv = (((af >> 19) & 1u) != 0) && (((af >> 20) & 1u) != 0);
            /* Only touch I2C on 3s supervision tick if PTN3222 wasn't tuned yet after cable attach */
            if (!d->eusbPtnOk || d->eusbPtn08 != 0x65u || d->eusbPtn0A != 0x03u) {
                syncPtn3222Repeater(d, isProv, FALSE);
            }
        } else {
            d->eusbPtnOk = 0;
        }
        syncM31HsPhy(d, FALSE);
        syncDwc3HostQuirks(d, FALSE);
    }
    publishUcsiSnapshot(d);
    /* Re-snapshot visible after publishUcsiSnapshot so next carries fresh eUSB/M31/DWC3 fields too */
    next.eusbPtnOk     = d->eusbPtnOk;
    next.eusbPtnMode   = d->eusbPtnMode;
    next.eusbPtn02     = d->eusbPtn02;
    next.eusbPtn08     = d->eusbPtn08;
    next.eusbPtn0A     = d->eusbPtn0A;
    next.eusbPtn0F     = d->eusbPtn0F;
    next.eusbPtn10     = d->eusbPtn10;
    next.dwc3HostOk    = d->dwc3HostOk;
    next.eusbTunes     = d->eusbTunes;
    next.dwc3HostTunes = d->dwc3HostTunes;
    next.dwc3Portsc1   = d->dwc3Portsc1;
    next.dwc3Portsc2   = d->dwc3Portsc2;
    next.dwc3Guctl1    = d->dwc3Guctl1;
    next.dwc3Guctl3    = d->dwc3Guctl3;
    next.dwc3D010      = d->dwc3D010;
    next.m31Ok         = d->m31Ok;
    next.m31Mode       = d->m31Mode;
    next.tcsrUsb2En    = d->tcsrUsb2En;
    next.qusb2Bcr      = d->qusb2Bcr;
    next.m31Inits      = d->m31Inits;
    next.m31R3c        = d->m31R3c;
    next.m31R50        = d->m31R50;
    next.m31R54        = d->m31R54;
    next.m31R64        = d->m31R64;
    next.m31RB8        = d->m31RB8;
    next.m31R17c       = d->m31R17c;
    next.dpFsaFn12     = d->dpFsaFn12;
    next.dpFsaSt07     = d->dpFsaSt07;
    publishDiag(d, &next);
}

static void ucsiFail(DeviceContext *d, uint64_t now)
{
    d->ucsiErrors++;
    d->ucsiInFlight    = 0;
    d->ucsiStage       = UcsiIdle;
    d->ucsiWire        = 0;
    d->ucsiInitialized = FALSE;
    d->ucsiScanMask    = 0;
    d->ucsiAckPort     = 0;
    d->ucsiRetryMs     = now + 3000ULL;
    publishUcsiSnapshot(d);
}

static void ucsiBeginAck(DeviceContext *d, uint8_t nextStage, BOOLEAN ackConn)
{
    d->ucsiStage     = UcsiAck;
    d->ucsiNextStage = nextStage;
    d->ucsiAckConn   = ackConn;
    d->ucsiWire      = 0;
}

static void handleUcsiRx(DeviceContext *d, const uint8_t *buf, uint32_t len, uint64_t now)
{
    uint32_t type   = rdLe32(buf + 4);
    uint32_t opcode = rdLe32(buf + 8);

    if (opcode == UCSI_OP_NOTIFY) {
        if (len >= 20 && rdLe32(buf + 16) == 0u) {
            d->ucsiNotifies++;
            if (d->ucsiInitialized) {
                if (d->ucsiStage == UcsiIdle && !d->ucsiInFlight) {
                    d->ucsiStage = UcsiNotifyRead;
                    d->ucsiWire  = 0;
                    d->ucsiCmdMs = now;
                } else if (d->ucsiWire == 2 && !d->ucsiInFlight) {
                    d->ucsiPollMs = now;
                }
            }
        }
        return;
    }

    if (type != PBM_TYPE_REQUEST || opcode != d->ucsiInFlight) return;
    d->ucsiInFlight = 0;

    if (opcode == UCSI_OP_WRITE) {
        if (len < 16 || rdLe32(buf + 12) != 0u) {
            ucsiFail(d, now);
            return;
        }
        d->ucsiWire   = 2;
        d->ucsiPollMs = now + ((d->ucsiStage == UcsiReset) ? 30ULL : 10ULL);
        return;
    }

    /* UCSI_OP_READ response: 12B hdr + 48B mailbox + 4B rc = 64 bytes */
    if (len < 64) {
        ucsiFail(d, now);
        return;
    }
    uint16_t ver = rdLe16(buf + 12);
    uint32_t cci = rdLe32(buf + 16);
    uint32_t rc  = rdLe32(buf + 60);
    d->ucsiLastCci = cci;
    if (rc != 0u || ver < 0x0100u || ver > 0x0120u) {
        ucsiFail(d, now);
        return;
    }
    d->ucsiVersion = ver;

    if (d->ucsiStage == UcsiProbe) {
        if (!d->ucsiInitialized) {
            if (cci & (1u << 27)) {
                d->ucsiStage = UcsiClearReset;
                d->ucsiWire  = 0;
            } else {
                d->ucsiStage        = UcsiReset;
                d->ucsiWire         = 0;
                d->ucsiResetStartMs = now;
            }
        } else {
            d->ucsiScanMask = (d->ucsiConnectors >= 2u) ? 0x3u : 0x1u;
            d->ucsiAckPort  = 0;
            if (cci & (1u << 31)) {
                ucsiBeginAck(d, UcsiGetStatus, FALSE);
            } else {
                d->ucsiStage = UcsiGetStatus;
                d->ucsiWire  = 0;
            }
        }
        return;
    }

    if (d->ucsiStage == UcsiClearReset) {
        if (((cci & (1u << 31)) && !(cci & (1u << 28))) || (now >= d->ucsiCmdMs + 1500ULL)) {
            d->ucsiStage        = UcsiReset;
            d->ucsiWire         = 0;
            d->ucsiResetStartMs = now;
        } else {
            d->ucsiWire   = 2;
            d->ucsiPollMs = now + 30ULL;
        }
        return;
    }

    if (d->ucsiStage == UcsiReset) {
        if ((cci & (1u << 27)) && !(cci & (1u << 28))) {
            d->ucsiStage = UcsiEnableBasic;
            d->ucsiWire  = 0;
        } else if (now >= d->ucsiResetStartMs + 6000ULL) {
            ucsiFail(d, now);
        } else if (cci != 0u && !(cci & (1u << 28))) {
            d->ucsiWire   = 0;
            d->ucsiPollMs = now + 30ULL;
        } else {
            d->ucsiWire   = 2;
            d->ucsiPollMs = now + 30ULL;
        }
        return;
    }

    /* BUSY: wait and re-poll */
    if (cci & (1u << 28)) {
        d->ucsiWire   = 2;
        d->ucsiPollMs = now + 100ULL;
        return;
    }

    uint8_t chConn = (uint8_t)((cci >> 1) & 0x7Fu);
    if ((chConn == 1u || chConn == 2u) && d->ucsiAckPort == 0u) {
        /* Latch the changed connector ONCE so we query & ACK it first without
         * re-setting already-queried bits in ucsiScanMask while ACK is pending! */
        uint8_t allMask = (d->ucsiConnectors >= 2u) ? 0x3u : 0x1u;
        d->ucsiAckPort   = chConn;
        d->ucsiScanMask |= allMask;
    }

    if (d->ucsiStage == UcsiNotifyRead) {
        if (cci & ((1u << 25) | (1u << 26) | (1u << 27) | (1u << 30))) {
            ucsiFail(d, now);
            return;
        }
        uint8_t nextSt = (d->ucsiScanMask != 0) ? UcsiGetStatus : UcsiIdle;
        if (cci & (1u << 31)) {
            ucsiBeginAck(d, nextSt, FALSE);
        } else {
            d->ucsiStage = nextSt;
            d->ucsiWire  = 0;
        }
        return;
    }

    /* Error / Not Supported / Cancel / Unexpected Reset */
    if (cci & ((1u << 25) | (1u << 26) | (1u << 27) | (1u << 30))) {
        ucsiFail(d, now);
        return;
    }

    if (d->ucsiStage == UcsiAck) {
        if (!(cci & (1u << 29))) {
            d->ucsiWire   = 2;
            d->ucsiPollMs = now + 50ULL;
            return;
        }
        if (d->ucsiAckConn) {
            /* Connector-change ACK just completed; clear ucsiAckPort so any NEW
             * change reported in a later CCI can be latched cleanly. */
            d->ucsiAckPort = 0;
        }
        d->ucsiStage = d->ucsiNextStage;
        d->ucsiWire  = 0;
        if (d->ucsiStage == UcsiIdle) {
            if (d->ucsiScanMask != 0) {
                d->ucsiStage = UcsiGetStatus;
            } else {
                d->ucsiNextRefreshMs = now + 15000ULL;
                updateUsbMuxFromUcsi(d);
            }
        }
        return;
    }

    /* Waiting for COMMAND_COMPLETE */
    if (!(cci & (1u << 31))) {
        d->ucsiWire   = 2;
        d->ucsiPollMs = now + 50ULL;
        return;
    }

    uint8_t payload = (uint8_t)((cci >> 8) & 0xFFu);
    const uint8_t *msg = buf + 28;

    if (d->ucsiStage == UcsiEnableBasic) {
        ucsiBeginAck(d, UcsiGetCap, FALSE);
    } else if (d->ucsiStage == UcsiGetCap) {
        if (payload >= 7) {
            uint8_t n = msg[4] & 0x7Fu;
            d->ucsiConnectors = (n >= 2u) ? 2u : (n == 1u ? 1u : 2u);
            d->ucsiFeatures   = rdLe16(msg + 5);
        } else {
            d->ucsiConnectors = 2u;
            d->ucsiFeatures   = 0;
        }
        ucsiBeginAck(d, UcsiEnableEvents, FALSE);
    } else if (d->ucsiStage == UcsiEnableEvents) {
        d->ucsiInitialized = TRUE;
        d->ucsiScanMask    = (d->ucsiConnectors >= 2u) ? 0x3u : 0x1u;
        d->ucsiAckPort     = 0;
        ucsiBeginAck(d, UcsiGetStatus, FALSE);
    } else if (d->ucsiStage == UcsiGetStatus) {
        uint8_t p = d->ucsiQueryPort;
        if (p == 1u || p == 2u) {
            if (payload >= 8) {
                d->portFlags[p - 1u] = rdLe32(msg + 0);
                d->portRdo[p - 1u]   = rdLe32(msg + 4);
                d->portValidMask    |= (uint8_t)(1u << (p - 1u));
            }
            d->ucsiScanMask &= (uint8_t)~(1u << (p - 1u));
        }
        BOOLEAN ackConn = (d->ucsiAckPort == p && p != 0);
        uint8_t nextSt  = (d->ucsiScanMask != 0) ? UcsiGetStatus : UcsiIdle;
        ucsiBeginAck(d, nextSt, ackConn);
    } else {
        ucsiFail(d, now);
    }
}

static void handlePanRx(DeviceContext *d, const uint8_t *buf, uint32_t len)
{
    uint32_t type = rdLe32(buf + 4);
    uint32_t op   = rdLe32(buf + 8);
    if (type == PBM_TYPE_NOTIFY && (op & 0xFFu) == PAN_OP_NOTIFY && len >= 16) {
        uint32_t copyLen = len - 12u;
        if (copyLen > 16u) copyLen = 16u;
        RtlZeroMemory(d->panRaw, sizeof(d->panRaw));
        RtlCopyMemory(d->panRaw, buf + 12, copyLen);

        d->panPort   = buf[12];
        d->panOrient = buf[13];
        d->panMux    = buf[14];
        d->panCount++;
        d->panAckPending = TRUE;
        d->panAckPort    = buf[12];

        /* Port 0 = C1 (Long Edge), which owns SM8750 DP0 + QMP PHY + FSA4480 @ 0x43 */
        if (buf[12] == 0u) {
            uint8_t dpByte = (len >= 21u) ? buf[20] : 0u;
            dpHandlePan(d, buf[13], buf[14], dpByte);
        }
        if (d->ucsiInitialized) {
            d->ucsiScanMask |= (d->ucsiConnectors >= 2u) ? 0x3u : 0x1u;
        }
        publishUcsiSnapshot(d);
        d->refreshWanted = TRUE;
        return;
    }
    if (type == PBM_TYPE_REQUEST && op == PAN_OP_REQ) {
        d->panInFlight = FALSE;
    }
}

/* ---- Cycle & Packet Processing (PASSIVE_LEVEL under opLock) ---- */
static void advanceCursor(DeviceContext *d, uint64_t now)
{
    d->getInFlight = FALSE;
    d->cursor++;
    while (d->cursor < FldCount && !wantFld(d, d->cursor)) {
        d->cursor++;
    }
    if (d->cursor >= FldCount) {
        d->cursor = 0xFFu;
        d->visible.cyclesDone++;
        evaluateAndSupervise(d);
        d->nextCycleMs = now + 3000ULL;
    }
}

static void startCycle(DeviceContext *d, uint64_t now, BOOLEAN slow)
{
    if (d->cursor != 0xFFu) {
        d->refreshWanted = TRUE;
        if (slow) d->slowDue = TRUE;
        return;
    }
    d->slowDue = slow || !d->cyclesKnown || (d->designMah == 0) || (now >= d->nextSlowMs);
    if (d->slowDue) {
        d->nextSlowMs = now + 60000ULL;
    }
    d->cursor = 0;
    while (d->cursor < FldCount && !wantFld(d, d->cursor)) {
        d->cursor++;
    }
    if (d->cursor >= FldCount) {
        d->cursor = 0xFFu;
    }
}

static void handleRxPacket(DeviceContext *d, const uint8_t *buf, uint32_t len, uint64_t now)
{
    d->visible.rxCount++;
    if (len < 12) return;
    uint32_t owner = rdLe32(buf);
    if (owner == UCSI_OWNER) {
        handleUcsiRx(d, buf, len, now);
        return;
    }
    if (owner == PAN_OWNER) {
        handlePanRx(d, buf, len);
        return;
    }
    if (owner != PBM_OWNER) return;
    uint32_t opcode = rdLe32(buf + 8);

    if (opcode == PBM_OP_NOTIFY) {
        d->visible.lastNotify = (len >= 16) ? rdLe32(buf + 12) : 0;
        d->refreshWanted = TRUE;
        return;
    }
    if (opcode == PBM_OP_SET_NOTIFY) {
        d->notifyReqInFlight = FALSE;
        d->notifyEnabled     = TRUE;
        return;
    }
    if (opcode == PBM_OP_BAT_SET || opcode == PBM_OP_USB_SET || opcode == PBM_OP_HQ_SET) {
        if (d->setInFlight && len >= 24 && opcode == d->flightSet.opcode) {
            int32_t rc = (int32_t)rdLe32(buf + 20);
            d->setInFlight         = FALSE;
            d->visible.lastSetOp   = d->flightSet.opcode;
            d->visible.lastSetProp = d->flightSet.prop;
            d->visible.lastSetVal  = d->flightSet.value;
            d->visible.lastSetRc   = rc;
            if (rc == 0) {
                d->visible.setsOk++;
            } else {
                d->visible.setsFailed++;
                d->visible.lastFailOp   = d->flightSet.opcode;
                d->visible.lastFailProp = d->flightSet.prop;
                d->visible.lastFailVal  = d->flightSet.value;
                d->visible.lastFailRc   = rc;
            }
            d->refreshWanted = TRUE;
        }
        return;
    }
    if (opcode == PBM_OP_BAT_GET || opcode == PBM_OP_USB_GET || opcode == PBM_OP_HQ_GET) {
        if (d->rawGetInFlight && len >= 24 && opcode == d->rawGetReqOp) {
            uint32_t prop = rdLe32(buf + 12);
            int32_t  val  = (int32_t)rdLe32(buf + 16);
            int32_t  res  = (int32_t)rdLe32(buf + 20);
            d->rawGetInFlight = FALSE;
            WdfSpinLockAcquire(d->stateLock);
            d->visible.rawGetOp   = opcode;
            d->visible.rawGetProp = prop;
            d->visible.rawGetVal  = val;
            d->visible.rawGetRc   = res;
            d->visible.rawGetSeq++;
            WdfSpinLockRelease(d->stateLock);
            return;
        }
        if (d->getInFlight && d->cursor < FldCount && len >= 24) {
            uint32_t prop = rdLe32(buf + 12);
            int32_t  val  = (int32_t)rdLe32(buf + 16);
            uint32_t res  = rdLe32(buf + 20);
            if (opcode == kFieldMap[d->cursor].opcode && prop == kFieldMap[d->cursor].prop) {
                if (res == 0) {
                    d->val[d->cursor]  = val;
                    d->validMask      |= (1ULL << d->cursor);
                } else {
                    d->validMask &= ~(1ULL << d->cursor);
                }
                advanceCursor(d, now);
            }
        }
    }
}

static BOOLEAN sendGlink(DeviceContext *d, size_t bytes, uint64_t now)
{
    if (!d->chanHandle || !d->glinkApi.GLinkTx) return FALSE;
    d->txSeq++;
    InterlockedExchange(&d->txBusy, 1);
    d->txStartedMs = now;
    int rc = d->glinkApi.GLinkTx(
        d->chanHandle,
        (const void *)(uintptr_t)d->txSeq,
        d->txBuf,
        bytes,
        GLINK_TX_REQ_INTENT);
    d->visible.lastGlinkRc = rc;
    if (rc != 0) {
        InterlockedExchange(&d->txBusy, 0);
        return FALSE;
    }
    d->visible.txSent++;
    return TRUE;
}

static void teardownGlink(DeviceContext *d)
{
    InterlockedExchange(&d->closing, 1);
    InterlockedExchange(&d->chanConnected, 0);
    InterlockedExchange(&d->chanRemoteDisc, 0);
    InterlockedExchange(&d->linkUp, 0);
    InterlockedExchange(&d->txBusy, 0);

    if (d->linkId.handle && d->glinkApiReady && d->glinkApi.GLinkDeregisterLinkStateCb) {
        (void)d->glinkApi.GLinkDeregisterLinkStateCb(d->linkId.handle);
    }
    d->linkId.handle = NULL;

    if (d->chanHandle && d->glinkApiReady && d->glinkApi.GLinkClose) {
        glink_handle_type h = d->chanHandle;
        d->chanHandle = NULL;
        KeClearEvent(&d->closeDoneEvt);
        int rc = d->glinkApi.GLinkClose(h);
        if (rc == 0 && KeGetCurrentIrql() == PASSIVE_LEVEL) {
            LARGE_INTEGER waitTimeout;
            waitTimeout.QuadPart = -20000000LL; /* 2 seconds */
            (void)KeWaitForSingleObject(&d->closeDoneEvt, Executive, KernelMode, FALSE, &waitTimeout);
        }
        if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
            LARGE_INTEGER drainDelay;
            drainDelay.QuadPart = -1000000LL; /* 100 ms DPC drain barrier */
            (void)KeDelayExecutionThread(KernelMode, FALSE, &drainDelay);
        }
    }
    d->chanHandle = NULL;

    if (d->glinkApiReady && d->glinkApi.InterfaceHeader.InterfaceDereference) {
        d->glinkApi.InterfaceHeader.InterfaceDereference(d->glinkApi.InterfaceHeader.Context);
    }
    RtlZeroMemory(&d->glinkApi, sizeof(d->glinkApi));
    d->glinkApiReady = FALSE;

    if (d->glinkTarget) {
        WdfIoTargetClose(d->glinkTarget);
        WdfObjectDelete(d->glinkTarget);
        d->glinkTarget = NULL;
    }

    d->notifySent        = FALSE;
    d->notifyEnabled     = FALSE;
    d->notifyReqInFlight = FALSE;
    d->getInFlight       = FALSE;
    d->setInFlight       = FALSE;
    d->rawGetInFlight    = FALSE;
    d->initSynced        = FALSE;
    d->limitSynced       = FALSE;
    d->cursor            = 0xFFu;
    d->panEnableSent     = FALSE;
    d->panInFlight       = FALSE;
    d->panAckPending     = FALSE;
    d->ucsiStage         = UcsiIdle;
    d->ucsiWire          = 0;
    d->ucsiInFlight      = 0;
    d->ucsiInitialized   = FALSE;
    d->ucsiScanMask      = 0;
    d->ucsiAckPort       = 0;
    d->ucsiRetryMs       = 0;
    InterlockedExchange(&d->closing, 0);
}

static void pollStep(DeviceContext *d)
{
    uint64_t now = nowMs();

    /* 1. Handle GLink device interface arrival / removal */
    WCHAR symCopy[260];
    USHORT symLen = 0;
    BOOLEAN doOpenTarget = FALSE;
    BOOLEAN doRemoveTarget = FALSE;

    WdfSpinLockAcquire(d->rxLock);
    if (d->glinkSymRemoved) {
        d->glinkSymRemoved = FALSE;
        doRemoveTarget = TRUE;
    }
    if (d->glinkSymPending && d->glinkSymLen > 0) {
        RtlCopyMemory(symCopy, d->glinkSymBuf, sizeof(symCopy));
        symLen = d->glinkSymLen;
        d->glinkSymPending = FALSE;
        doOpenTarget = TRUE;
    }
    WdfSpinLockRelease(d->rxLock);

    if (doRemoveTarget) {
        teardownGlink(d);
    }

    if (doOpenTarget || (!d->glinkApiReady && d->glinkSymLen > 0)) {
        if (!doOpenTarget) {
            WdfSpinLockAcquire(d->rxLock);
            RtlCopyMemory(symCopy, d->glinkSymBuf, sizeof(symCopy));
            symLen = d->glinkSymLen;
            WdfSpinLockRelease(d->rxLock);
        }
        teardownGlink(d);
        if (symLen > 0) {
            UNICODE_STRING symStr = { symLen, sizeof(symCopy), symCopy };
            WDFIOTARGET target = NULL;
            NTSTATUS st = WdfIoTargetCreate(d->wdfDev, WDF_NO_OBJECT_ATTRIBUTES, &target);
            if (NT_SUCCESS(st)) {
                WDF_IO_TARGET_OPEN_PARAMS openParams;
                WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&openParams, &symStr, 0x001F0000);
                st = WdfIoTargetOpen(target, &openParams);
                if (NT_SUCCESS(st)) {
                    RtlZeroMemory(&d->glinkApi, sizeof(d->glinkApi));
                    st = WdfIoTargetQueryForInterface(
                        target,
                        &kGuidGlinkApiInterface,
                        (PINTERFACE)&d->glinkApi,
                        sizeof(GLINK_API_INTERFACE),
                        1,
                        NULL);
                    if (NT_SUCCESS(st) &&
                        d->glinkApi.GLinkRegisterLinkStateCb &&
                        d->glinkApi.GLinkOpen &&
                        d->glinkApi.GLinkClose &&
                        d->glinkApi.GLinkTx &&
                        d->glinkApi.GLinkQueueRxIntent &&
                        d->glinkApi.GLinkRxDone) {
                        d->glinkTarget   = target;
                        d->glinkApiReady = TRUE;
                        RtlZeroMemory(&d->linkId, sizeof(d->linkId));
                        d->linkId.version       = 1;
                        d->linkId.xport         = "SMEM";
                        d->linkId.remote_ss     = "lpass";
                        d->linkId.link_notifier = onGlinkLinkState;
                        int rc = d->glinkApi.GLinkRegisterLinkStateCb(&d->linkId, d);
                        d->visible.lastGlinkRc = rc;
                    } else {
                        WdfIoTargetClose(target);
                        WdfObjectDelete(target);
                    }
                } else {
                    WdfObjectDelete(target);
                }
            }
        }
    }

    /* 2. Handle remote channel disconnect */
    if (InterlockedExchange(&d->chanRemoteDisc, 0) && d->chanHandle) {
        glink_handle_type h = d->chanHandle;
        d->chanHandle = NULL;
        if (d->glinkApiReady && d->glinkApi.GLinkClose) {
            KeClearEvent(&d->closeDoneEvt);
            int rc = d->glinkApi.GLinkClose(h);
            if (rc == 0 && KeGetCurrentIrql() == PASSIVE_LEVEL) {
                LARGE_INTEGER waitTimeout;
                waitTimeout.QuadPart = -15000000LL;
                (void)KeWaitForSingleObject(&d->closeDoneEvt, Executive, KernelMode, FALSE, &waitTimeout);
            }
        }
        d->notifySent        = FALSE;
        d->notifyEnabled     = FALSE;
        d->notifyReqInFlight = FALSE;
        d->getInFlight       = FALSE;
        d->setInFlight       = FALSE;
        d->rawGetInFlight    = FALSE;
        d->initSynced        = FALSE;
        d->limitSynced       = FALSE;
        d->cursor            = 0xFFu;
        d->panEnableSent     = FALSE;
        d->panInFlight       = FALSE;
        d->panAckPending     = FALSE;
        d->ucsiStage         = UcsiIdle;
        d->ucsiWire          = 0;
        d->ucsiInFlight      = 0;
        d->ucsiInitialized   = FALSE;
        d->ucsiScanMask      = 0;
        d->ucsiAckPort       = 0;
        d->ucsiRetryMs       = 0;
        InterlockedExchange(&d->txBusy, 0);
    }

    /* 3. Open "PMIC_RTR_ADSP_APPS" once link to "lpass" is UP */
    if (d->glinkApiReady && InterlockedCompareExchange(&d->linkUp, 0, 0) && !d->chanHandle) {
        glink_open_config_type cfg;
        RtlZeroMemory(&cfg, sizeof(cfg));
        cfg.transport            = "SMEM";
        cfg.remote_ss            = "lpass";
        cfg.name                 = "PMIC_RTR_ADSP_APPS";
        cfg.options              = 0;
        cfg.priv                 = d;
        cfg.notify_rx            = onGlinkRx;
        cfg.notify_tx_done       = onGlinkTxDone;
        cfg.notify_state         = onGlinkState;
        cfg.notify_rx_intent_req = onGlinkRxIntentReq;
        cfg.notify_rx_intent     = onGlinkRxIntent;
        cfg.notify_rx_sigs       = onGlinkRxSigs;
        cfg.notify_rx_abort      = onGlinkAbort;
        cfg.notify_tx_abort      = onGlinkAbort;

        glink_handle_type h = NULL;
        int rc = d->glinkApi.GLinkOpen(&cfg, &h);
        d->visible.lastGlinkRc = rc;
        if (rc == 0 && h != NULL) {
            d->chanHandle  = h;
            d->notifySent  = FALSE;
            d->initSynced  = FALSE;
            d->limitSynced = FALSE;
            d->cursor      = 0xFFu;
            d->nextCycleMs = now;
        }
    }

    /* 4. Drain RX ring */
    for (;;) {
        RxFrame frame;
        BOOLEAN got = FALSE;
        WdfSpinLockAcquire(d->rxLock);
        if (d->rxCount > 0) {
            frame = d->rxRing[d->rxHead];
            d->rxHead = (d->rxHead + 1) % RX_RING_SLOTS;
            d->rxCount--;
            got = TRUE;
        }
        WdfSpinLockRelease(d->rxLock);
        if (!got) break;
        handleRxPacket(d, frame.bytes, frame.len, now);
    }

    /* 5. Guard TX / request timeouts */
    if (InterlockedCompareExchange(&d->txBusy, 0, 0) && now >= d->txStartedMs + 1500ULL) {
        InterlockedExchange(&d->txBusy, 0);
    }
    if ((d->notifyReqInFlight || d->setInFlight || d->rawGetInFlight || d->getInFlight ||
         d->panInFlight || d->ucsiInFlight) &&
        now >= d->reqDeadlineMs) {
        d->visible.timeouts++;
        if (d->notifyReqInFlight) {
            d->notifyReqInFlight = FALSE;
        } else if (d->panInFlight) {
            d->panInFlight = FALSE;
        } else if (d->ucsiInFlight) {
            ucsiFail(d, now);
        } else if (d->setInFlight) {
            d->setInFlight       = FALSE;
            d->visible.lastSetRc = -60;
            d->visible.setsFailed++;
        } else if (d->rawGetInFlight) {
            d->rawGetInFlight = FALSE;
            WdfSpinLockAcquire(d->stateLock);
            d->visible.rawGetOp   = d->rawGetReqOp;
            d->visible.rawGetProp = d->rawGetReqProp;
            d->visible.rawGetRc   = -60;
            d->visible.rawGetSeq++;
            WdfSpinLockRelease(d->stateLock);
        } else if (d->getInFlight && d->cursor < FldCount) {
            d->validMask &= ~(1ULL << d->cursor);
            advanceCursor(d, now);
        }
    }
    if (d->ucsiStage != UcsiIdle && d->ucsiStage != UcsiReset && d->ucsiStage != UcsiClearReset &&
        d->ucsiWire == 2 && !d->ucsiInFlight && now >= d->ucsiCmdMs + 4000ULL) {
        ucsiFail(d, now);
    }

    /* 6. Drive next outbound request if channel is connected and nothing is in flight */
    if (!InterlockedCompareExchange(&d->chanConnected, 0, 0)) {
        evaluateAndSupervise(d);
        return;
    }

    if (InterlockedCompareExchange(&d->txBusy, 0, 0) ||
        d->notifyReqInFlight || d->setInFlight || d->rawGetInFlight || d->getInFlight ||
        d->panInFlight || d->ucsiInFlight) {
        return;
    }

    if (!d->notifySent) {
        RtlZeroMemory(d->txBuf, 28);
        wrLe32(d->txBuf + 0, PBM_OWNER);
        wrLe32(d->txBuf + 4, PBM_TYPE_NOTIFY);
        wrLe32(d->txBuf + 8, PBM_OP_SET_NOTIFY);
        if (sendGlink(d, 28, now)) {
            d->notifySent        = TRUE;
            d->notifyReqInFlight = TRUE;
            d->reqDeadlineMs     = now + 1200ULL;
        }
        return;
    }

    if (!d->panEnableSent || d->panAckPending) {
        BOOLEAN isAck = d->panAckPending;
        RtlZeroMemory(d->txBuf, 24);
        wrLe32(d->txBuf + 0,  PAN_OWNER);
        wrLe32(d->txBuf + 4,  PBM_TYPE_REQUEST);
        wrLe32(d->txBuf + 8,  PAN_OP_REQ);
        wrLe32(d->txBuf + 12, isAck ? 0x11u : 0x10u);
        wrLe32(d->txBuf + 16, isAck ? (uint32_t)d->panAckPort : 0u);
        wrLe32(d->txBuf + 20, 0);
        if (sendGlink(d, 24, now)) {
            if (isAck) d->panAckPending = FALSE;
            else       d->panEnableSent = TRUE;
            d->panInFlight   = TRUE;
            d->reqDeadlineMs = now + 1200ULL;
        }
        return;
    }

    if (d->rawGetPending) {
        d->rawGetPending = FALSE;
        RtlZeroMemory(d->txBuf, 24);
        wrLe32(d->txBuf + 0,  PBM_OWNER);
        wrLe32(d->txBuf + 4,  PBM_TYPE_REQUEST);
        wrLe32(d->txBuf + 8,  d->rawGetReqOp);
        wrLe32(d->txBuf + 12, 0);
        wrLe32(d->txBuf + 16, d->rawGetReqProp);
        wrLe32(d->txBuf + 20, 0);
        if (sendGlink(d, 24, now)) {
            d->rawGetInFlight = TRUE;
            d->reqDeadlineMs  = now + 1200ULL;
        }
        return;
    }

    if (d->setQueued > 0) {
        SetReq req = d->setQueue[0];
        for (uint32_t i = 1; i < d->setQueued; i++) {
            d->setQueue[i - 1] = d->setQueue[i];
        }
        d->setQueued--;

        RtlZeroMemory(d->txBuf, 24);
        wrLe32(d->txBuf + 0,  PBM_OWNER);
        wrLe32(d->txBuf + 4,  PBM_TYPE_REQUEST);
        wrLe32(d->txBuf + 8,  req.opcode);
        wrLe32(d->txBuf + 12, 0);
        wrLe32(d->txBuf + 16, req.prop);
        wrLe32(d->txBuf + 20, req.value);
        if (sendGlink(d, 24, now)) {
            d->flightSet     = req;
            d->setInFlight   = TRUE;
            d->reqDeadlineMs = now + 1200ULL;
            d->visible.setsSent++;
        }
        return;
    }

    /* Drive UCSI (0x800B) dual-port state machine */
    if (d->ucsiStage == UcsiIdle) {
        if (!d->ucsiInitialized) {
            if (now >= d->ucsiRetryMs) {
                d->ucsiStage = UcsiProbe;
                d->ucsiWire  = 0;
            }
        } else if (d->ucsiScanMask != 0) {
            d->ucsiStage = UcsiGetStatus;
            d->ucsiWire  = 0;
        } else if (now >= d->ucsiNextRefreshMs) {
            d->ucsiScanMask = (d->ucsiConnectors >= 2u) ? 0x3u : 0x1u;
            d->ucsiStage    = UcsiGetStatus;
            d->ucsiWire     = 0;
        }
    }

    if (d->ucsiStage != UcsiIdle) {
        if (d->ucsiWire == 2 && now < d->ucsiPollMs) {
            /* Waiting for UCSI poll window: allow battery cycle to proceed below if active */
        } else {
            BOOLEAN doRead = (d->ucsiStage == UcsiProbe || d->ucsiStage == UcsiNotifyRead || d->ucsiWire == 2);
            if (doRead) {
                RtlZeroMemory(d->txBuf, 12);
                wrLe32(d->txBuf + 0, UCSI_OWNER);
                wrLe32(d->txBuf + 4, PBM_TYPE_REQUEST);
                wrLe32(d->txBuf + 8, UCSI_OP_READ);
                if (sendGlink(d, 12, now)) {
                    d->ucsiInFlight  = UCSI_OP_READ;
                    d->reqDeadlineMs = now + 1500ULL;
                }
                return;
            }
            uint64_t ctrl = 0;
            switch (d->ucsiStage) {
            case UcsiClearReset:
                ctrl = 0x05ULL;
                break;
            case UcsiReset:
                ctrl = 0x01ULL;
                break;
            case UcsiEnableBasic:
                ctrl = 0x80010005ULL;
                break;
            case UcsiGetCap:
                ctrl = 0x06ULL;
                break;
            case UcsiEnableEvents:
                ctrl = 0xD8050005ULL;
                if (d->ucsiFeatures & 16u)  ctrl |= 0x00600000ULL;
                if (d->ucsiFeatures & 64u)  ctrl |= 0x00020000ULL;
                if (d->ucsiFeatures & 128u) ctrl |= 0x00800000ULL;
                break;
            case UcsiGetStatus: {
                /* Always query the connector with a pending change (ucsiAckPort) FIRST
                 * so its connector-change bit gets ACKed before scanning the other port! */
                uint8_t p = 0;
                if (d->ucsiAckPort == 1u && (d->ucsiScanMask & 1u))      p = 1u;
                else if (d->ucsiAckPort == 2u && (d->ucsiScanMask & 2u)) p = 2u;
                else if (d->ucsiScanMask & 1u)                           p = 1u;
                else if (d->ucsiScanMask & 2u)                           p = 2u;
                if (p == 0) {
                    d->ucsiStage = UcsiIdle;
                    updateUsbMuxFromUcsi(d);
                    break;
                }
                d->ucsiQueryPort = p;
                ctrl = 0x12ULL | ((uint64_t)p << 16);
                break;
            }
            case UcsiAck:
                ctrl = 0x04ULL | (1ULL << 17) | (d->ucsiAckConn ? (1ULL << 16) : 0ULL);
                break;
            default:
                d->ucsiStage = UcsiIdle;
                break;
            }
            if (ctrl != 0) {
                RtlZeroMemory(d->txBuf, 64);
                wrLe32(d->txBuf + 0,  UCSI_OWNER);
                wrLe32(d->txBuf + 4,  PBM_TYPE_REQUEST);
                wrLe32(d->txBuf + 8,  UCSI_OP_WRITE);
                wrLe32(d->txBuf + 20, (uint32_t)(ctrl & 0xFFFFFFFFULL));
                wrLe32(d->txBuf + 24, (uint32_t)(ctrl >> 32));
                if (sendGlink(d, 64, now)) {
                    d->ucsiInFlight  = UCSI_OP_WRITE;
                    d->ucsiCmdMs     = now;
                    d->reqDeadlineMs = now + 1500ULL;
                }
                return;
            }
        }
    }

    if (d->cursor == 0xFFu) {
        if (d->refreshWanted || now >= d->nextCycleMs) {
            d->refreshWanted = FALSE;
            startCycle(d, now, FALSE);
        }
    }

    if (d->cursor < FldCount) {
        RtlZeroMemory(d->txBuf, 24);
        wrLe32(d->txBuf + 0,  PBM_OWNER);
        wrLe32(d->txBuf + 4,  PBM_TYPE_REQUEST);
        wrLe32(d->txBuf + 8,  kFieldMap[d->cursor].opcode);
        wrLe32(d->txBuf + 12, 0);
        wrLe32(d->txBuf + 16, kFieldMap[d->cursor].prop);
        wrLe32(d->txBuf + 20, 0);
        if (sendGlink(d, 24, now)) {
            d->getInFlight   = TRUE;
            d->reqDeadlineMs = now + 1200ULL;
        }
    }
}

static void onPollTimer(WDFTIMER timer)
{
    DeviceContext *d = GetDevCtx((WDFDEVICE)WdfTimerGetParentObject(timer));
    if (!InterlockedCompareExchange(&d->running, 0, 0)) return;

    WdfWaitLockAcquire(d->opLock, NULL);
    pollStep(d);
    uint64_t now = nowMs();
    BOOLEAN fastUsb = (now < d->fastUsbSyncUntilMs);
    if (fastUsb) {
        syncPtn3222Repeater(d, FALSE, FALSE);
        syncM31HsPhy(d, FALSE);
        syncDwc3HostQuirks(d, FALSE);
        publishUcsiSnapshot(d);
    }
    BOOLEAN busy = (!InterlockedCompareExchange(&d->chanConnected, 0, 0)) ||
                   d->notifyReqInFlight || d->setInFlight || d->rawGetInFlight || d->getInFlight ||
                   d->panInFlight || d->ucsiInFlight || d->panAckPending || !d->panEnableSent ||
                   (d->ucsiStage != UcsiIdle) || (d->ucsiScanMask != 0) ||
                   d->rawGetPending || (d->setQueued > 0) || (d->cursor != 0xFFu) || d->refreshWanted;
    WdfWaitLockRelease(d->opLock);

    if (InterlockedCompareExchange(&d->running, 0, 0)) {
        WdfTimerStart(timer, WDF_REL_TIMEOUT_IN_MS(busy ? 30 : (fastUsb ? 80 : 2000)));
    }
}

/* ---- WDM IRP Preprocess (QCDX DP HPD QueryInterface + Diag IOCTLs + BattC IOCTLs + WMI) ---- */
static NTSTATUS wdmPreprocess(WDFDEVICE dev, PIRP irp)
{
    DeviceContext *d = GetDevCtx(dev);
    PIO_STACK_LOCATION io = IoGetCurrentIrpStackLocation(irp);

    if (io->MajorFunction == IRP_MJ_PNP && io->MinorFunction == IRP_MN_QUERY_INTERFACE) {
        const GUID *reqGuid = io->Parameters.QueryInterface.InterfaceType;
        if (reqGuid && RtlCompareMemory(reqGuid, &kGuidQcdxDpHpd, sizeof(GUID)) == sizeof(GUID)) {
            NTSTATUS st = STATUS_INVALID_PARAMETER;
            PINTERFACE iface = io->Parameters.QueryInterface.Interface;
            if (iface && io->Parameters.QueryInterface.Size >= 0x80u && io->Parameters.QueryInterface.Version >= 1u) {
                uint8_t *raw = (uint8_t *)iface;
                PVOID qctx = io->Parameters.QueryInterface.InterfaceSpecificData;
                PFN_QCDX_HPD_EVENT evFn  = *(PFN_QCDX_HPD_EVENT *)(raw + 0x60);
                PFN_QCDX_HPD_IRQ   irqFn = *(PFN_QCDX_HPD_IRQ *)(raw + 0x68);

                WdfSpinLockAcquire(d->dpLock);
                d->dpQcdxCtx       = qctx;
                d->dpQcdxHpdEvent  = evFn;
                d->dpQcdxHpdIrq    = irqFn;
                d->dpQcdxRefCount  = 1;
                d->dpQcdxActive    = (evFn != NULL);
                d->dpLastSentState = d->dpPort0State;
                d->dpQcdxQueryCount++;
                WdfSpinLockRelease(d->dpLock);

                iface->Size               = 0x80u;
                iface->Version            = 1u;
                iface->Context            = d;
                iface->InterfaceReference = onQcdxIfRef;
                iface->InterfaceDereference = onQcdxIfDeref;
                *(PVOID *)(raw + 0x40)    = (PVOID)&d->dpPort0State;
                *(PVOID *)(raw + 0x48)    = NULL;
                *(PVOID *)(raw + 0x50)    = NULL;
                *(PVOID *)(raw + 0x58)    = NULL;

                publishUcsiSnapshot(d);
                st = STATUS_SUCCESS;
            }
            irp->IoStatus.Information = 0;
            irp->IoStatus.Status = st;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return st;
        }
        IoSkipCurrentIrpStackLocation(irp);
        return WdfDeviceWdmDispatchPreprocessedIrp(dev, irp);
    }

    if (io->MajorFunction == IRP_MJ_DEVICE_CONTROL) {
        ULONG code = io->Parameters.DeviceIoControl.IoControlCode;
        if (code == IOCTL_Y700_BATT_GET_DIAG) {
            NTSTATUS st = STATUS_BUFFER_TOO_SMALL;
            if (io->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(Y700BattDiag)) {
                *(Y700BattDiag *)irp->AssociatedIrp.SystemBuffer = getSnapshot(d);
                st = STATUS_SUCCESS;
            }
            irp->IoStatus.Information = NT_SUCCESS(st) ? sizeof(Y700BattDiag) : 0;
            irp->IoStatus.Status = st;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return st;
        }
        if (code == IOCTL_Y700_BATT_CMD) {
            NTSTATUS st = STATUS_INVALID_PARAMETER;
            if (io->Parameters.DeviceIoControl.InputBufferLength >= sizeof(Y700BattCmd) &&
                KeGetCurrentIrql() == PASSIVE_LEVEL) {
                Y700BattCmd cmd = *(const Y700BattCmd *)irp->AssociatedIrp.SystemBuffer;
                WdfWaitLockAcquire(d->opLock, NULL);
                st = STATUS_SUCCESS;
                switch (cmd.cmd) {
                case Y700BattCmdRefresh:
                    d->slowDue = TRUE;
                    d->refreshWanted = TRUE;
                    if (d->ucsiInitialized) {
                        d->ucsiScanMask |= (d->ucsiConnectors >= 2u) ? 0x3u : 0x1u;
                    }
                    break;
                case Y700BattCmdRearm:
                    d->needRearm = TRUE;
                    d->slowDue = TRUE;
                    d->refreshWanted = TRUE;
                    break;
                case Y700BattCmdSetBypass:
                    if (cmd.arg0 <= 1u) {
                        d->bypassWanted  = (cmd.arg0 != 0);
                        d->refreshWanted = TRUE;
                        queueSet(d, PBM_OP_HQ_SET, HQ_PROP_CHARGING_ENABLE, d->bypassWanted ? 0u : 1u);
                        d->bypassApplied = d->bypassWanted;
                    } else {
                        st = STATUS_INVALID_PARAMETER;
                    }
                    break;
                case Y700BattCmdSetLim:
                    if (cmd.arg0 == 0u || cmd.arg0 == 100u || (cmd.arg0 >= 55u && cmd.arg0 <= 99u)) {
                        d->chargeLimitPct = (cmd.arg0 == 100u) ? 0u : cmd.arg0;
                        d->limitSynced    = FALSE;
                        queueChargeLimitConfig(d);
                        d->refreshWanted  = TRUE;
                    } else {
                        st = STATUS_INVALID_PARAMETER;
                    }
                    break;
                case Y700BattCmdRawSet:
                    if (cmd.arg0 == PBM_OP_BAT_SET || cmd.arg0 == PBM_OP_USB_SET || cmd.arg0 == PBM_OP_HQ_SET) {
                        queueSet(d, cmd.arg0, cmd.arg1, cmd.arg2);
                        d->refreshWanted = TRUE;
                    } else {
                        st = STATUS_INVALID_PARAMETER;
                    }
                    break;
                case Y700BattCmdRawGet:
                    if (cmd.arg0 == PBM_OP_BAT_GET || cmd.arg0 == PBM_OP_USB_GET || cmd.arg0 == PBM_OP_HQ_GET) {
                        d->rawGetReqOp   = cmd.arg0;
                        d->rawGetReqProp = cmd.arg1;
                        d->rawGetPending = TRUE;
                    } else {
                        st = STATUS_INVALID_PARAMETER;
                    }
                    break;
                case Y700BattCmdSetUsbMux:
                    if (cmd.arg0 <= 2u) {
                        d->usbMuxOverride = (uint8_t)cmd.arg0;
                        if (d->usbMuxOverride == 1u || d->usbMuxOverride == 2u) {
                            (void)applyGpio29Mux(d, d->usbMuxOverride);
                            publishUcsiSnapshot(d);
                        } else {
                            if (d->ucsiInitialized) {
                                d->ucsiScanMask |= (d->ucsiConnectors >= 2u) ? 0x3u : 0x1u;
                            }
                            updateUsbMuxFromUcsi(d);
                        }
                    } else {
                        st = STATUS_INVALID_PARAMETER;
                    }
                    break;
                case Y700BattCmdSetEusb:
                    if (cmd.arg0 == 0u) {
                        d->eusbPtnMode = 0u;
                        d->m31Mode     = 0u;
                        d->dwc3LpmMode = 0u;
                        updateUsbMuxFromUcsi(d);
                    } else if (cmd.arg0 == 1u && cmd.arg1 <= 0xFFu) {
                        d->eusbPtnMode     = 1u;
                        d->eusbPtnManual02 = (uint8_t)cmd.arg1;
                        syncPtn3222Repeater(d, TRUE, TRUE);
                        syncM31HsPhy(d, TRUE);
                        syncDwc3HostQuirks(d, TRUE);
                        publishUcsiSnapshot(d);
                    } else if (cmd.arg0 == 2u) {
                        uint32_t af = (d->usbMuxPort == 2u) ? d->portFlags[1] : d->portFlags[0];
                        BOOLEAN isProv = (((af >> 19) & 1u) != 0) && (((af >> 20) & 1u) != 0);
                        fsa4480SubEnsureUsb(d, FALSE);
                        syncPtn3222Repeater(d, isProv, TRUE);
                        syncM31HsPhy(d, TRUE);
                        syncDwc3HostQuirks(d, TRUE);
                        fsa4480Probe(d);
                        publishUcsiSnapshot(d);
                    } else if (cmd.arg0 == 3u && cmd.arg1 <= 1u) {
                        d->m31Mode = (uint8_t)cmd.arg1;
                        uint32_t af = (d->usbMuxPort == 2u) ? d->portFlags[1] : d->portFlags[0];
                        BOOLEAN isProv = (((af >> 19) & 1u) != 0) && (((af >> 20) & 1u) != 0);
                        syncPtn3222Repeater(d, isProv, TRUE);
                        syncM31HsPhy(d, TRUE);
                        syncDwc3HostQuirks(d, TRUE);
                        publishUcsiSnapshot(d);
                    } else if (cmd.arg0 == 4u) {
                        /* Match Lenovo fsa4480-i2c.ko & fsa4480-sub-i2c.ko digital USB reset sequence */
                        (void)fsa4480WriteReg(d, 0x1Eu, 0x01u);
                        KeStallExecutionProcessor(100);
                        for (uint8_t r = 0x08u; r <= 0x0Fu; r++) (void)fsa4480WriteReg(d, r, 0x00u);
                        (void)fsa4480WriteReg(d, 0x10u, 0x09u);
                        if (d->dpFsaId == 0xF1u) (void)fsa4480WriteReg(d, 0x1Cu, 0x00u);
                        d->dpFsaValid = FALSE;
                        fsa4480Configure(d, (uint8_t)d->dpPort0AltMode, d->dpLastOrient);
                        fsa4480Probe(d);
                        fsa4480SubEnsureUsb(d, TRUE);
                        publishUcsiSnapshot(d);
                    } else if (cmd.arg0 == 5u && cmd.arg1 <= 3u) {
                        d->dwc3LpmMode = (uint8_t)cmd.arg1;
                        syncDwc3HostQuirks(d, TRUE);
                        publishUcsiSnapshot(d);
                    } else {
                        st = STATUS_INVALID_PARAMETER;
                    }
                    break;
                default:
                    st = STATUS_INVALID_PARAMETER;
                    break;
                }
                WdfWaitLockRelease(d->opLock);
                if (NT_SUCCESS(st) && InterlockedCompareExchange(&d->running, 0, 0)) {
                    WdfTimerStart(d->tick, WDF_REL_TIMEOUT_IN_MS(5));
                }
            }
            irp->IoStatus.Information = 0;
            irp->IoStatus.Status = st;
            IoCompleteRequest(irp, IO_NO_INCREMENT);
            return st;
        }
    }

    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
        SYSCTL_IRP_DISPOSITION disp = IrpForward;
        NTSTATUS st = STATUS_NOT_SUPPORTED;
        WdfWaitLockAcquire(d->lifeLock, NULL);
        if (d->battClass) {
            if (io->MajorFunction == IRP_MJ_SYSTEM_CONTROL) {
                st = BatteryClassSystemControl(d->battClass, &d->wmi, WdfDeviceWdmGetDeviceObject(dev), irp, &disp);
            } else {
                st = BatteryClassIoctl(d->battClass, irp);
                if (st != STATUS_NOT_SUPPORTED) {
                    disp = IrpProcessed;
                }
            }
        }
        WdfWaitLockRelease(d->lifeLock);
        if (disp == IrpNotCompleted) {
            IoCompleteRequest(irp, IO_NO_INCREMENT);
        }
        if (disp == IrpProcessed || disp == IrpNotCompleted) {
            return st;
        }
    }

    IoSkipCurrentIrpStackLocation(irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(dev, irp);
}

/* ---- PnP / Power Lifecycle ---- */
static NTSTATUS evtD0Entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    UNREFERENCED_PARAMETER(prev);
    DeviceContext *d = GetDevCtx(dev);
    InterlockedExchange(&d->running, 1);
    WdfTimerStart(d->tick, WDF_REL_TIMEOUT_IN_MS(100));
    return STATUS_SUCCESS;
}

static NTSTATUS evtD0Exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    UNREFERENCED_PARAMETER(target);
    DeviceContext *d = GetDevCtx(dev);
    InterlockedExchange(&d->running, 0);
    WdfTimerStop(d->tick, TRUE);
    return STATUS_SUCCESS;
}

/* The ADSP charger_pd only (re)opens PMIC_RTR_ADSP_APPS on a link-up event, so a
 * live unload permanently orphans the channel until reboot. Veto query-stop /
 * query-remove so PnP defers driver updates / disables to the next boot instead. */
static NTSTATUS evtQueryStop(WDFDEVICE dev)
{
    UNREFERENCED_PARAMETER(dev);
    return STATUS_UNSUCCESSFUL;
}

static NTSTATUS evtQueryRemove(WDFDEVICE dev)
{
    UNREFERENCED_PARAMETER(dev);
    return STATUS_UNSUCCESSFUL;
}

static NTSTATUS evtSelfManagedIoInit(WDFDEVICE dev)
{
    DeviceContext *d = GetDevCtx(dev);

    BATTERY_MINIPORT_INFO_V1_1 info;
    RtlZeroMemory(&info, sizeof(info));
    info.MajorVersion        = BATTERY_CLASS_MAJOR_VERSION;
    info.MinorVersion        = BATTERY_CLASS_MINOR_VERSION_1;
    info.Context             = d;
    info.QueryTag            = battQueryTag;
    info.QueryInformation    = battQueryInfo;
    info.SetInformation      = battSetInfo;
    info.QueryStatus         = battQueryStatus;
    info.SetStatusNotify     = battSetStatusNotify;
    info.DisableStatusNotify = battDisableStatusNotify;
    info.Pdo                 = WdfDeviceWdmGetPhysicalDevice(dev);
    info.Fdo                 = WdfDeviceWdmGetDeviceObject(dev);

    d->wmi.QueryWmiRegInfo   = wmiQueryRegInfo;
    d->wmi.QueryWmiDataBlock = wmiQueryDataBlock;

    WdfWaitLockAcquire(d->lifeLock, NULL);
    NTSTATUS st = BatteryClassInitializeDevice((PBATTERY_MINIPORT_INFO)&info, &d->battClass);
    WdfWaitLockRelease(d->lifeLock);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    d->wmiRegistered = NT_SUCCESS(IoWMIRegistrationControl(info.Fdo, WMIREG_ACTION_REGISTER));

    {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = (LONGLONG)Y700_TLMM_GPIO29_PA;
        d->gpio29   = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        pa.QuadPart = (LONGLONG)Y700_TLMM_GPIO52_PA;
        d->gpio52   = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        pa.QuadPart = (LONGLONG)Y700_TLMM_GPIO53_PA;
        d->gpio53   = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        pa.QuadPart = (LONGLONG)Y700_GCC_QUSB2_PA;
        d->gccQusb2 = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
        pa.QuadPart = (LONGLONG)Y700_GCC_USB30_PA;
        d->gccUsb   = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
        pa.QuadPart = (LONGLONG)Y700_M31_PHY_PA;
        d->m31Phy   = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        pa.QuadPart = (LONGLONG)Y700_TCSR_USB2_PA;
        d->tcsrUsb2 = (volatile ULONG *)MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        pa.QuadPart = (LONGLONG)Y700_QMP_PHY_PA;
        d->qmpPhy   = (volatile ULONG *)MmMapIoSpaceEx(pa, Y700_QMP_PHY_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        pa.QuadPart = (LONGLONG)Y700_QSCRATCH_DP_PA;
        d->qsDp     = (volatile ULONG *)MmMapIoSpaceEx(pa, Y700_QSCRATCH_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        pa.QuadPart = (LONGLONG)Y700_DWC3_CORE_PA;
        d->dwc3     = (volatile ULONG *)MmMapIoSpaceEx(pa, Y700_DWC3_CORE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
        syncGpio29Readback(d);
        fsa4480Probe(d);
        fsa4480SubEnsureUsb(d, FALSE);
        (void)dpUsb3ClksOk(d);
        syncPtn3222Repeater(d, FALSE, FALSE);
        syncM31HsPhy(d, FALSE);
        syncDwc3HostQuirks(d, FALSE);
        publishUcsiSnapshot(d);
    }

    (void)IoRegisterPlugPlayNotification(
        EventCategoryDeviceInterfaceChange,
        PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
        (PVOID)&kGuidDevInterfaceGlink,
        WdfDriverWdmGetDriverObject(WdfGetDriver()),
        onGlinkPnpNotify,
        d,
        &d->pnpNotifyEntry);

    WdfTimerStart(d->tick, WDF_REL_TIMEOUT_IN_MS(50));
    return STATUS_SUCCESS;
}

static void evtSelfManagedIoCleanup(WDFDEVICE dev)
{
    DeviceContext *d = GetDevCtx(dev);
    InterlockedExchange(&d->running, 0);
    WdfTimerStop(d->tick, TRUE);

    if (d->pnpNotifyEntry) {
        (void)IoUnregisterPlugPlayNotificationEx(d->pnpNotifyEntry);
        d->pnpNotifyEntry = NULL;
    }

    WdfWaitLockAcquire(d->opLock, NULL);
    teardownGlink(d);
    if (d->gpio29) { MmUnmapIoSpace((PVOID)d->gpio29, PAGE_SIZE);          d->gpio29 = NULL; }
    if (d->gpio52)   { MmUnmapIoSpace((PVOID)d->gpio52,   PAGE_SIZE);          d->gpio52   = NULL; }
    if (d->gpio53)   { MmUnmapIoSpace((PVOID)d->gpio53,   PAGE_SIZE);          d->gpio53   = NULL; }
    if (d->gccQusb2) { MmUnmapIoSpace((PVOID)d->gccQusb2, PAGE_SIZE);          d->gccQusb2 = NULL; }
    if (d->gccUsb)   { MmUnmapIoSpace((PVOID)d->gccUsb,   PAGE_SIZE);          d->gccUsb   = NULL; }
    if (d->m31Phy)   { MmUnmapIoSpace((PVOID)d->m31Phy,   PAGE_SIZE);          d->m31Phy   = NULL; }
    if (d->tcsrUsb2) { MmUnmapIoSpace((PVOID)d->tcsrUsb2, PAGE_SIZE);          d->tcsrUsb2 = NULL; }
    if (d->qmpPhy)   { MmUnmapIoSpace((PVOID)d->qmpPhy,   Y700_QMP_PHY_SIZE);  d->qmpPhy   = NULL; }
    if (d->qsDp)   { MmUnmapIoSpace((PVOID)d->qsDp,   Y700_QSCRATCH_SIZE);  d->qsDp   = NULL; }
    if (d->dwc3)   { MmUnmapIoSpace((PVOID)d->dwc3,   Y700_DWC3_CORE_SIZE); d->dwc3   = NULL; }
    WdfWaitLockRelease(d->opLock);

    if (d->wmiRegistered) {
        (void)IoWMIRegistrationControl(WdfDeviceWdmGetDeviceObject(dev), WMIREG_ACTION_DEREGISTER);
        d->wmiRegistered = FALSE;
    }

    WdfWaitLockAcquire(d->lifeLock, NULL);
    if (d->battClass) {
        (void)BatteryClassUnload(d->battClass);
        d->battClass = NULL;
    }
    WdfWaitLockRelease(d->lifeLock);
}

static NTSTATUS evtDeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT devInit)
{
    UNREFERENCED_PARAMETER(driver);

    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceD0Entry              = evtD0Entry;
    pnp.EvtDeviceD0Exit               = evtD0Exit;
    pnp.EvtDeviceSelfManagedIoInit    = evtSelfManagedIoInit;
    pnp.EvtDeviceSelfManagedIoCleanup = evtSelfManagedIoCleanup;
    pnp.EvtDeviceQueryStop            = evtQueryStop;
    pnp.EvtDeviceQueryRemove          = evtQueryRemove;
    WdfDeviceInitSetPnpPowerEventCallbacks(devInit, &pnp);

    WdfDeviceInitSetDeviceType(devInit, FILE_DEVICE_BATTERY);

    NTSTATUS st = WdfDeviceInitAssignWdmIrpPreprocessCallback(devInit, wdmPreprocess, IRP_MJ_DEVICE_CONTROL, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    st = WdfDeviceInitAssignWdmIrpPreprocessCallback(devInit, wdmPreprocess, IRP_MJ_SYSTEM_CONTROL, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    UCHAR qiMinor = IRP_MN_QUERY_INTERFACE;
    st = WdfDeviceInitAssignWdmIrpPreprocessCallback(devInit, wdmPreprocess, IRP_MJ_PNP, &qiMinor, 1);
    if (!NT_SUCCESS(st)) return st;

    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, DeviceContext);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;

    WDFDEVICE dev = NULL;
    st = WdfDeviceCreate(&devInit, &attrs, &dev);
    if (!NT_SUCCESS(st)) return st;

    DeviceContext *d = GetDevCtx(dev);
    d->wdfDev          = dev;
    d->cursor          = 0xFFu;
    d->visible.version = Y700_BATT_DIAG_VERSION;
    d->visible.layout  = LAYOUT_LENOVO_HQ;
    KeInitializeEvent(&d->closeDoneEvt, NotificationEvent, FALSE);

    WDF_OBJECT_ATTRIBUTES childAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&childAttrs);
    childAttrs.ParentObject = dev;

    st = WdfWaitLockCreate(&childAttrs, &d->lifeLock);
    if (!NT_SUCCESS(st)) return st;
    st = WdfWaitLockCreate(&childAttrs, &d->opLock);
    if (!NT_SUCCESS(st)) return st;
    st = WdfSpinLockCreate(&childAttrs, &d->stateLock);
    if (!NT_SUCCESS(st)) return st;
    st = WdfSpinLockCreate(&childAttrs, &d->rxLock);
    if (!NT_SUCCESS(st)) return st;
    st = WdfSpinLockCreate(&childAttrs, &d->dpLock);
    if (!NT_SUCCESS(st)) return st;

    WDF_TIMER_CONFIG tcfg;
    WDF_TIMER_CONFIG_INIT(&tcfg, onPollTimer);
    tcfg.AutomaticSerialization = FALSE;
    childAttrs.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfTimerCreate(&tcfg, &childAttrs, &d->tick);
    if (!NT_SUCCESS(st)) return st;

    UNICODE_STRING symLink;
    RtlInitUnicodeString(&symLink, L"\\DosDevices\\Y700AuxBatt");
    (void)WdfDeviceCreateSymbolicLink(dev, &symLink);

    st = WdfDeviceCreateDeviceInterface(dev, &kGuidDiagInterface, NULL);
    if (!NT_SUCCESS(st)) return st;
    return WdfDeviceCreateDeviceInterface(dev, &kGuidQcdxDpHpd, NULL);
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driverObj, PUNICODE_STRING registryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, evtDeviceAdd);
    WDFDRIVER drv = NULL;
    NTSTATUS st = WdfDriverCreate(driverObj, registryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, &drv);
    if (NT_SUCCESS(st)) {
        RtlInitUnicodeString(&g_ServicePath, WdfDriverGetRegistryPath(drv));
    }
    return st;
}
