/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef Y700_AUX_BATT_H
#define Y700_AUX_BATT_H

#include <stdint.h>

/* {8D3861E6-215D-479F-9A4E-69377004BA77} */
#define Y700_AUXBATT_DIAG_GUID \
    { 0x8d3861e6, 0x215d, 0x479f, { 0x9a, 0x4e, 0x69, 0x37, 0x70, 0x04, 0xba, 0x77 } }

#define Y700_BATT_DIAG_VERSION 0x2026122Eu

#define IOCTL_Y700_BATT_GET_DIAG \
    CTL_CODE(FILE_DEVICE_BATTERY, 0x820, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_Y700_BATT_CMD \
    CTL_CODE(FILE_DEVICE_BATTERY, 0x821, METHOD_BUFFERED, FILE_ANY_ACCESS)

enum {
    Y700BattCmdRefresh   = 1,
    Y700BattCmdRearm     = 2,
    Y700BattCmdSetBypass = 3, /* arg0 = 0 (normal charging) or 1 (Lenovo bypass charging) */
    Y700BattCmdSetLim    = 4, /* arg0 = 0/100 (full charge) or 55..99 (%) */
    Y700BattCmdRawSet    = 5, /* arg0 = opcode (0x31/0x33/0x61), arg1 = prop, arg2 = val */
    Y700BattCmdRawGet    = 6, /* arg0 = opcode (0x30/0x32/0x60), arg1 = prop */
    Y700BattCmdSetUsbMux = 7, /* arg0 = 0 (auto UCSI), 1 (force C1 long edge), 2 (force C2 short edge) */
    Y700BattCmdSetEusb   = 8, /* arg0 = 0 (auto), 1 (force PTN3222 LINK_CTL1 = arg1 & 0xFF), 2 (re-apply DWC3+PTN3222 host tune) */
};

typedef struct {
    uint32_t cmd;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t arg2;
} Y700BattCmd;

typedef struct {
    uint32_t version;
    uint8_t  glinkIfaceOk;
    uint8_t  linkUp;
    uint8_t  chanOpen;
    uint8_t  chanConnected;
    uint8_t  notifyEnabled;
    uint8_t  layout;        /* 3 = Lenovo TB322FU QTI+HQ */
    uint8_t  qualified;
    uint8_t  valid;

    uint8_t  cellPhase;     /* 0=Off, 1=Normal, 2=Full, 3=Held */
    uint8_t  bypassMode;    /* 0=Charging enabled, 1=Bypass mode */
    uint8_t  usbOnline;
    uint8_t  plugInitDone;

    uint8_t  cpMasterOk;    /* SC8541 Master Charge Pump detected */
    uint8_t  cpSlaveOk;     /* SC8541 Slave Charge Pump detected */
    uint8_t  qtiLimitEn;    /* BAT_GET 24: battmngr_set_charging_limit::enable */
    uint8_t  hqInputActive; /* 1 if cached INPUT_SUSPEND (HQ_GET 27) == 0 */

    uint32_t tag;
    uint32_t status;        /* 1=Charging, 2=Discharging, 3=Idle, 4=Full */
    uint32_t present;
    uint32_t soc100;        /* 0..10000 (0.01%) */
    int32_t  voltageMv;
    int32_t  voltMaxMv;     /* BAT_GET 8 readback (mV) */
    int32_t  currentMa;     /* signed: +charging, -discharging */
    int32_t  rateMw;        /* signed: +charging, -discharging */
    int32_t  tempCentiC;    /* 0.01 C */
    int32_t  cycles;
    uint32_t designMah;
    uint32_t fullMah;

    uint32_t chgEnRead;     /* HQ_GET 49: CHARGING_ENABLE */
    uint32_t fccUaRead;
    uint32_t fccMaxUaRead;
    uint32_t chgEnTarget;
    uint32_t chargeLimitPct;

    uint32_t vbusMv;        /* Active VBUS reported by ADSP (USB_GET 1, mV) */
    uint32_t vbusC1Mv;      /* USB_GET 1 (mV) */
    uint32_t vbusC2Mv;      /* reserved, always 0 (no verified side-port VBUS property) */
    int32_t  ibusMa;        /* Active IBUS (max of PMIC & SC8541 CP total, mA) */
    int32_t  ibusPmicMa;    /* USB_GET 3: PMIC buck IBUS (mA) */
    int32_t  ibusTotalMa;   /* HQ_GET 48: SC8541 CP_Master + CP_Slave + PMIC IBUS (mA) */
    uint32_t iclUa;
    uint32_t usbMaxUa;
    uint32_t adapterType;
    uint32_t realType;

    uint32_t txSent;
    uint32_t rxCount;
    uint32_t cyclesDone;
    uint32_t setsSent;
    uint32_t setsOk;
    uint32_t setsFailed;
    uint32_t timeouts;
    uint32_t rearms;
    uint32_t lastNotify;

    uint32_t lastSetOp;
    uint32_t lastSetProp;
    uint32_t lastSetVal;
    int32_t  lastSetRc;
    uint32_t lastFailOp;
    uint32_t lastFailProp;
    uint32_t lastFailVal;
    int32_t  lastFailRc;

    uint32_t rawGetSeq;
    uint32_t rawGetOp;
    uint32_t rawGetProp;
    int32_t  rawGetVal;
    int32_t  rawGetRc;

    int32_t  lastGlinkRc;
    uint64_t validMask;

    /* v1.0.0.8+: Dual USB-C UCSI (0x800B) + USBC_PAN (0x800C) + TLMM GPIO 29 Auto-Mux */
    uint8_t  ucsiReady;
    uint8_t  ucsiStage;
    uint8_t  ucsiConnectors;
    uint8_t  usbMuxPort;     /* Current GPIO 29 routing: 1 = C1 (long edge, LOW), 2 = C2 (short edge, HIGH), 0 = unmapped */
    uint8_t  usbMuxOverride; /* 0 = auto (UCSI), 1 = forced C1, 2 = forced C2 */
    uint8_t  gpio29Mapped;
    uint8_t  panPort;
    uint8_t  panOrient;
    uint8_t  panMux;
    uint8_t  portValidMask;  /* bit 0 = C1 queried, bit 1 = C2 queried */
    uint16_t ucsiVersion;
    uint32_t portFlags[2];   /* Raw UCSI GET_CONNECTOR_STATUS dword 0 for C1 [0] and C2 [1] */
    uint32_t portRdo[2];     /* Raw UCSI GET_CONNECTOR_STATUS dword 1 (RDO) for C1 [0] and C2 [1] */
    uint32_t ucsiLastCci;
    uint32_t ucsiNotifies;
    uint32_t ucsiErrors;
    uint32_t panCount;
    uint32_t usbMuxSwitches;
    uint32_t gpio29Ctl;
    uint32_t gpio29Io;

    /* v1.0.0.13+: C1 (Long Edge) Native DisplayPort Alt-Mode Bridge (QCDX HPD + FSA4480 + QMP PHY) */
    uint8_t  dpQcdxActive;
    uint8_t  dpPort0State;      /* 0=disconnected, 1..6=pin A..F normal, 7..12=pin A..F flipped */
    uint8_t  dpPort0AltMode;    /* 0=none, 1=USB3, 2=DP 4-lane, 3=USB3+DP 2-lane, 4=audio */
    uint8_t  dpLastOrient;
    uint8_t  dpLastMode;
    uint8_t  dpLastDpByte;      /* bit7=irq, bit6=hpd, bits5:0=pin */
    uint8_t  dpFsaOk;
    uint8_t  dpFsaId;           /* FSA4480 reg 0x00 Device ID */
    uint8_t  dpFsaSel;          /* FSA4480 reg 0x05 SWITCH_SELECT */
    uint8_t  dpFsaEn;           /* FSA4480 reg 0x04 SWITCH_ENABLE */
    uint8_t  dpQmpMapOk;
    uint8_t  dpGccClksOk;
    uint32_t dpQcdxQueryCount;
    int32_t  dpQcdxEventStatus;
    int32_t  dpQcdxIrqStatus;
    uint32_t dpQmpSwitches;
    uint32_t dpQmpTypec;
    uint32_t dpQmpPhyMode;
    uint32_t dpQmpPcsStatus;
    uint32_t dpQmpResult;
    uint32_t dpUsbClkBefore;
    uint32_t dpUsbClkAfter;
    int32_t  dpUsbClkStatus;
    uint32_t dpUsbClkSwitches;
    uint32_t dpFsaGpioCtl[2];   /* TLMM GPIO 52 (SDA) and GPIO 53 (SCL) CTL readback */
    uint8_t  panRaw[16];        /* Latest USBC_PAN (0x800C / 0x16) 16-byte payload */

    /* v1.0.0.15+: NXP PTN3222 @ 0x4F eUSB2 Repeater + SM8750 DWC3 Host Quirks */
    uint8_t  eusbPtnOk;         /* 1 if PTN3222 @ 0x4F ACKed on I2C */
    uint8_t  eusbPtnMode;       /* 0 = auto (0x10 when OTG provider, 0x00 otherwise), 1 = manual override */
    uint8_t  eusbPtn02;         /* PTN3222 reg 0x02 LINK_CONTROL_1 */
    uint8_t  eusbPtn08;         /* PTN3222 reg 0x08 USB2_TX_CONTROL_2 (stock 0x65) */
    uint8_t  eusbPtn0A;         /* PTN3222 reg 0x0A USB2_HS_DISC_THRES (stock 0x03) */
    uint8_t  eusbPtn0F;         /* PTN3222 reg 0x0F DEVICE_STATUS */
    uint8_t  eusbPtn10;         /* PTN3222 reg 0x10 LINK_STATUS */
    uint8_t  dwc3HostOk;        /* 1 if DWC3 clocked in Host mode & tuned */
    uint32_t eusbTunes;         /* Count of PTN3222 tuning applications */
    uint32_t dwc3HostTunes;     /* Count of DWC3 Host quirk applications */
    uint32_t dwc3Portsc1;       /* xHCI PORTSC1 (USB2) readback */
    uint32_t dwc3Portsc2;       /* xHCI PORTSC2 (USB3) readback */
    uint32_t dwc3Guctl1;        /* DWC3 GUCTL1 (0xC11C) readback */
    uint32_t dwc3Guctl3;        /* DWC3 GUCTL3 (0xC60C) readback */
    uint32_t dwc3D010;          /* DWC3 eUSB2 link reg (0xD010) readback */

    /* v1.0.0.16+: SM8750 M31 eUSB2 HS PHY (0x088E3000) + TCSR_USB2_CLKREF (0x0F206008) */
    uint8_t  m31Ok;             /* 1 if M31 clocked, out of BCR reset, and initialized */
    uint8_t  m31Mode;           /* 0 = Android phy-msm-m31-eusb2 RMW, 1 = UEFI UsbConfigDxe */
    uint8_t  tcsrUsb2En;        /* TCSR_USB2_CLKREF_EN (0x0F206008) & 0xFF */
    uint8_t  qusb2Bcr;          /* GCC_QUSB2PHY_PRIM_BCR (0x00112000) & 0xFF */
    uint32_t m31Inits;          /* Count of M31 eUSB2 PHY re-initializations */
    uint32_t m31R3c;            /* M31[0x03C] HS_PHY_CTRL_COMMON0 */
    uint32_t m31R50;            /* M31[0x050] UTMI_CTRL0 */
    uint32_t m31R54;            /* M31[0x054] HS_PHY_CTRL2 (FSEL[6:4]=6 -> 38.4MHz) */
    uint32_t m31R64;            /* M31[0x064] UTMI_CTRL5 */
    uint32_t m31RB8;            /* M31[0x0B8] CFG1 (PLL_EN) */
    uint32_t m31R17c;           /* M31[0x17C] XCFGI_71_64 */
    uint8_t  dpFsaFn12;         /* FSA4480 reg 0x12 FUNCTION_ENABLE readback */
    uint8_t  dpFsaSt07;         /* FSA4480 reg 0x07 SWITCH_STATUS1 readback */
    uint8_t  dwc3LpmMode;       /* 0 = Lenovo dis-sending-cm-l1-quirk (0xC200|=0x140, GU1|=0x100), 1 = nolpm, 2 = susphy, 3 = slpm */
    uint8_t  subFsaOk;          /* C2 Short Edge FSA4480 @ 0x42 ACKed */
    uint8_t  subFsaId;          /* C2 FSA4480 @ 0x42 reg 0x00 Device ID */
    uint8_t  subFsaSel;         /* C2 FSA4480 @ 0x42 reg 0x05 SWITCH_SELECT */
    uint8_t  subFsaEn;          /* C2 FSA4480 @ 0x42 reg 0x04 SWITCH_ENABLE */
    uint8_t  _pad17[3];
    uint32_t m31R00;            /* M31[0x000] raw first register readback */
    uint32_t dwc3Usb2Cfg;       /* DWC3 GUSB2PHYCFG (0xC200) readback */
    uint32_t dwc3Guctl2;        /* DWC3 GUCTL2 (0xC2C0) readback */
} Y700BattDiag;

#endif
