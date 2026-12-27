/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <newdev.h>
#include <shellapi.h>
#include <stdint.h>
#include "Y700AuxBatt.h"

#ifndef FILE_DEVICE_BATTERY
#define FILE_DEVICE_BATTERY 0x00000029
#endif

static const GUID kBattClassGuid =
    { 0x72631e54, 0x78a4, 0x11d0, { 0xbc, 0xf7, 0x00, 0xaa, 0x00, 0xb7, 0xb3, 0x2a } };

void *memset(void *dst, int c, size_t n)
{
    volatile unsigned char *p = (volatile unsigned char *)dst;
    while (n--) *p++ = (unsigned char)c;
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}

static void outStr(const char *s)
{
    DWORD w = 0;
    const char *p = s;
    while (*p) p++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)(p - s), &w, NULL);
}

static void outWStr(const WCHAR *ws)
{
    char buf[512];
    int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, buf, sizeof(buf) - 1, NULL, NULL);
    if (n > 1) {
        buf[n - 1] = 0;
        outStr(buf);
    }
}

static void outI64(int64_t v)
{
    char buf[32];
    int i = 30;
    buf[31] = 0;
    uint64_t u = (v < 0) ? (uint64_t)(-v) : (uint64_t)v;
    if (u == 0) {
        outStr("0");
        return;
    }
    while (u > 0 && i > 1) {
        buf[i--] = (char)('0' + (u % 10));
        u /= 10;
    }
    if (v < 0) buf[i--] = '-';
    outStr(&buf[i + 1]);
}

static void outHex64(uint64_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    char buf[19];
    buf[0] = '0'; buf[1] = 'x'; buf[18] = 0;
    for (int i = 15; i >= 0; i--) {
        buf[2 + (15 - i)] = hex[(v >> (i * 4)) & 0xF];
    }
    outStr(buf);
}

static void outFixed2(int32_t hundredths)
{
    if (hundredths < 0) {
        outStr("-");
        hundredths = -hundredths;
    }
    outI64(hundredths / 100);
    outStr(".");
    int rem = hundredths % 100;
    if (rem < 10) outStr("0");
    outI64(rem);
}

static const char *adapterName(uint32_t t)
{
    switch (t) {
    case 0:    return "Unknown";
    case 1:    return "USB_SDP (PC)";
    case 2:    return "USB_DCP (Charger)";
    case 3:    return "USB_CDP";
    case 4:    return "USB_ACA";
    case 5:    return "Type-C";
    case 6:    return "USB-PD";
    case 7:    return "USB-PD_DRP";
    case 8:    return "USB-PD_PPS";
    case 9:    return "BrickID";
    case 17:   return "USB-PD_SDP";
    case 0x80: return "QC2.0 (HVDCP)";
    case 0x81: return "QC3.0 (HVDCP_3)";
    case 0x82: return "QC3+ (HVDCP_3P5)";
    default:   return "Other";
    }
}

static const char *statusName(uint32_t s)
{
    switch (s) {
    case 1:  return "CHARGING";
    case 2:  return "DISCHARGING";
    case 3:  return "IDLE / NOT_CHARGING";
    case 4:  return "FULL";
    default: return "UNKNOWN";
    }
}

static const char *phaseName(uint8_t p)
{
    switch (p) {
    case 0:  return "Off (Unplugged)";
    case 1:  return "Normal (Autonomous Lenovo/QTI Charging)";
    case 2:  return "Full (Terminated)";
    case 3:  return "Held (User Charge Limit)";
    default: return "?";
    }
}

static int ensureRootDeviceAndInstall(const WCHAR *infPath)
{
    WCHAR fullInf[MAX_PATH];
    if (!GetFullPathNameW(infPath, MAX_PATH, fullInf, NULL)) {
        outStr("ERR: GetFullPathNameW failed\r\n");
        return 1;
    }

    HDEVINFO set = SetupDiGetClassDevsW(NULL, L"ROOT", NULL, DIGCF_ALLCLASSES);
    BOOL exists = FALSE;
    if (set != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA dev;
        dev.cbSize = sizeof(dev);
        for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); i++) {
            WCHAR hwid[256];
            RtlZeroMemory(hwid, sizeof(hwid));
            if (SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, NULL, (PBYTE)hwid, sizeof(hwid) - 4, NULL)) {
                for (const WCHAR *p = hwid; *p; p += lstrlenW(p) + 1) {
                    if (CompareStringOrdinal(p, -1, L"ROOT\\Y700BATTERY", -1, TRUE) == CSTR_EQUAL) {
                        exists = TRUE;
                        DWORD cfgFlags = 0;
                        if (SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_CONFIGFLAGS, NULL, (PBYTE)&cfgFlags, sizeof(cfgFlags), NULL)) {
                            if (cfgFlags & 0x00000001u) {
                                cfgFlags &= ~0x00000001u;
                                SetupDiSetDeviceRegistryPropertyW(set, &dev, SPDRP_CONFIGFLAGS, (const BYTE *)&cfgFlags, sizeof(cfgFlags));
                                SP_PROPCHANGE_PARAMS pcp;
                                RtlZeroMemory(&pcp, sizeof(pcp));
                                pcp.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
                                pcp.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
                                pcp.StateChange = DICS_ENABLE;
                                pcp.Scope = DICS_FLAG_GLOBAL;
                                SetupDiSetClassInstallParamsW(set, &dev, &pcp.ClassInstallHeader, sizeof(pcp));
                                SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, set, &dev);
                            }
                        }
                        break;
                    }
                }
            }
            if (exists) break;
        }
        SetupDiDestroyDeviceInfoList(set);
    }

    if (!exists) {
        outStr("Creating ROOT\\Y700BATTERY device node...\r\n");
        HDEVINFO devSet = SetupDiCreateDeviceInfoList(&kBattClassGuid, NULL);
        if (devSet == INVALID_HANDLE_VALUE) {
            outStr("ERR: SetupDiCreateDeviceInfoList failed\r\n");
            return 2;
        }
        SP_DEVINFO_DATA devInfo;
        devInfo.cbSize = sizeof(devInfo);
        if (!SetupDiCreateDeviceInfoW(devSet, L"Battery", &kBattClassGuid, L"Y700 TB322FU ADSP Battery & Charger", NULL, DICD_GENERATE_ID, &devInfo)) {
            outStr("ERR: SetupDiCreateDeviceInfoW failed\r\n");
            SetupDiDestroyDeviceInfoList(devSet);
            return 3;
        }
        static const WCHAR multiHwId[] = L"ROOT\\Y700BATTERY\0";
        if (!SetupDiSetDeviceRegistryPropertyW(devSet, &devInfo, SPDRP_HARDWAREID, (const BYTE *)multiHwId, sizeof(multiHwId))) {
            outStr("ERR: SPDRP_HARDWAREID failed\r\n");
            SetupDiDestroyDeviceInfoList(devSet);
            return 4;
        }
        if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devSet, &devInfo)) {
            outStr("ERR: DIF_REGISTERDEVICE failed\r\n");
            SetupDiDestroyDeviceInfoList(devSet);
            return 5;
        }
        SetupDiDestroyDeviceInfoList(devSet);
    }

    outStr("Installing driver from ");
    outWStr(fullInf);
    outStr("...\r\n");
    BOOL reboot = FALSE;
    if (!UpdateDriverForPlugAndPlayDevicesW(NULL, L"ROOT\\Y700BATTERY", fullInf, INSTALLFLAG_FORCE, &reboot)) {
        DWORD err = GetLastError();
        outStr("ERR: UpdateDriverForPlugAndPlayDevicesW failed, err=");
        outI64((int64_t)err);
        outStr("\r\n");
        return 6;
    }
    outStr("OK: Y700AuxBatt installed (rebootReq=");
    outI64(reboot ? 1 : 0);
    outStr(")\r\n");
    return 0;
}

/* Stage a package into the DriverStore WITHOUT touching the running driver, and
 * flag ROOT\Y700BATTERY for reinstall so PnP picks the newest package at next boot
 * (before the old driver ever opens the ADSP GLink channel). */
#define Y700_CONFIGFLAG_REINSTALL 0x00000020u
static int stageForNextBoot(const WCHAR *infPath)
{
    WCHAR fullInf[MAX_PATH];
    if (!GetFullPathNameW(infPath, MAX_PATH, fullInf, NULL)) {
        outStr("ERR: GetFullPathNameW failed\r\n");
        return 1;
    }
    WCHAR oemName[MAX_PATH];
    RtlZeroMemory(oemName, sizeof(oemName));
    if (!SetupCopyOEMInfW(fullInf, NULL, SPOST_PATH, 0, oemName, MAX_PATH, NULL, NULL)) {
        outStr("ERR: SetupCopyOEMInfW failed, err=");
        outI64((int64_t)GetLastError());
        outStr("\r\n");
        return 2;
    }
    outStr("OK: staged ");
    outWStr(fullInf);
    outStr(" -> ");
    outWStr(oemName);
    outStr("\r\n");

    HDEVINFO set = SetupDiGetClassDevsW(NULL, L"ROOT", NULL, DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) {
        outStr("ERR: SetupDiGetClassDevsW failed\r\n");
        return 3;
    }
    int rc = 4;
    SP_DEVINFO_DATA dev;
    dev.cbSize = sizeof(dev);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); i++) {
        WCHAR hwid[256];
        RtlZeroMemory(hwid, sizeof(hwid));
        if (!SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, NULL, (PBYTE)hwid, sizeof(hwid) - 4, NULL)) continue;
        BOOL match = FALSE;
        for (const WCHAR *p = hwid; *p; p += lstrlenW(p) + 1) {
            if (CompareStringOrdinal(p, -1, L"ROOT\\Y700BATTERY", -1, TRUE) == CSTR_EQUAL) { match = TRUE; break; }
        }
        if (!match) continue;
        DWORD cfg = 0;
        SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_CONFIGFLAGS, NULL, (PBYTE)&cfg, sizeof(cfg), NULL);
        DWORD next = (cfg | Y700_CONFIGFLAG_REINSTALL) & ~0x00000001u;
        if (!SetupDiSetDeviceRegistryPropertyW(set, &dev, SPDRP_CONFIGFLAGS, (const BYTE *)&next, sizeof(next))) {
            outStr("ERR: SPDRP_CONFIGFLAGS write failed, err=");
            outI64((int64_t)GetLastError());
            outStr("\r\n");
            rc = 5;
        } else {
            outStr("OK: ROOT\\Y700BATTERY ConfigFlags ");
            outHex64(cfg);
            outStr(" -> ");
            outHex64(next);
            outStr(" (REINSTALL at next boot; running driver untouched)\r\n");
            rc = 0;
        }
        break;
    }
    if (rc == 4) outStr("ERR: ROOT\\Y700BATTERY not found\r\n");
    SetupDiDestroyDeviceInfoList(set);
    return rc;
}

static HANDLE openDiag(void)
{
    return CreateFileW(
        L"\\\\.\\Y700AuxBatt",
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL,
        OPEN_EXISTING,
        0,
        NULL);
}

static const char *ucsiPartnerName(uint32_t p)
{
    switch (p) {
    case 1:  return "DFP";
    case 2:  return "UFP";
    case 3:  return "Cable";
    case 4:  return "Cable+UFP";
    case 5:  return "Debug";
    case 6:  return "Audio";
    default: return "None";
    }
}

static void printPortSummary(const char *label, uint32_t flags, int valid)
{
    outStr(label);
    if (!valid) {
        outStr("unread");
        return;
    }
    uint32_t conn = (flags >> 19) & 1u;
    if (!conn) {
        outStr("empty");
        return;
    }
    uint32_t prov = (flags >> 20) & 1u;
    uint32_t op   = (flags >> 16) & 7u;
    uint32_t usbf = (flags >> 21) & 1u;
    uint32_t part = (flags >> 29) & 7u;
    outStr(ucsiPartnerName(part));
    outStr(prov ? " SRC" : " SNK");
    if (op == 3u) outStr(" PD");
    if (usbf)     outStr(" USB");
    outStr(" (flags="); outHex64(flags); outStr(")");
}

static int printStatus(void)
{
    HANDLE h = openDiag();
    if (h == INVALID_HANDLE_VALUE) {
        outStr("ERR: Cannot open \\\\.\\Y700AuxBatt, err=");
        outI64((int64_t)GetLastError());
        outStr("\r\n");
        return 1;
    }

    Y700BattDiag d;
    RtlZeroMemory(&d, sizeof(d));
    DWORD got = 0;
    if (!DeviceIoControl(h, IOCTL_Y700_BATT_GET_DIAG, NULL, 0, &d, sizeof(d), &got, NULL)) {
        outStr("ERR: IOCTL_Y700_BATT_GET_DIAG failed, err=");
        outI64((int64_t)GetLastError());
        outStr("\r\n");
        CloseHandle(h);
        return 2;
    }
    CloseHandle(h);

    outStr("=== Y700AuxBatt Live Telemetry (diag ");
    outHex64(d.version);
    outStr(") ===\r\n");
    outStr("GLink       : iface="); outI64(d.glinkIfaceOk);
    outStr(" linkUp="); outI64(d.linkUp);
    outStr(" chanOpen="); outI64(d.chanOpen);
    outStr(" connected="); outI64(d.chanConnected);
    outStr(" notify="); outI64(d.notifyEnabled);
    outStr(" layout="); outStr(d.layout == 3 ? "LENOVO_QTI_HQ" : "OTHER");
    outStr(" lastRc="); outI64(d.lastGlinkRc);
    outStr("\r\n");

    outStr("Battery     : valid="); outI64(d.valid);
    outStr(" SOC="); outFixed2((int32_t)d.soc100); outStr("%");
    outStr(" Vbat="); outI64(d.voltageMv); outStr("mV (Vmax="); outI64(d.voltMaxMv); outStr("mV)");
    outStr(" Ibat="); if (d.currentMa > 0) outStr("+"); outI64(d.currentMa); outStr("mA (");
    if (d.rateMw > 0) outStr("+"); outFixed2(d.rateMw / 10); outStr("W)");
    outStr(" Temp="); outFixed2(d.tempCentiC); outStr("C\r\n");

    outStr("Pack & CP   : status="); outStr(statusName(d.status));
    outStr(" ("); outI64(d.status); outStr(")");
    outStr(" cycles="); outI64(d.cycles);
    outStr(" full="); outI64(d.fullMah); outStr("/"); outI64(d.designMah); outStr("mAh");
    outStr(" SC8541_CP(M/S)="); outI64(d.cpMasterOk); outStr("/"); outI64(d.cpSlaveOk);
    outStr("\r\n");

    outStr("Supervision : phase="); outStr(phaseName(d.cellPhase));
    outStr(" HQ_CHG_EN(read/tgt)="); outI64(d.chgEnRead); outStr("/"); outI64(d.chgEnTarget);
    outStr(" HQ_IN_ACT="); outI64(d.hqInputActive);
    if (d.version < 0x20261227u) outStr("(legacy HQ50, unreliable)");
    outStr(" QTI_LIM_EN="); outI64(d.qtiLimitEn);
    outStr(" limitPct="); outI64(d.chargeLimitPct); outStr("%");
    outStr(" bypass="); outI64(d.bypassMode);
    outStr(" FCC="); outI64(d.fccUaRead / 1000); outStr("/"); outI64(d.fccMaxUaRead / 1000); outStr("mA\r\n");

    int64_t busPowerMw = ((int64_t)d.vbusMv * (int64_t)d.ibusMa) / 1000LL;
    outStr("USB Input   : online="); outI64(d.usbOnline);
    outStr(" VBUS="); outI64(d.vbusMv); outStr("mV");
    if (d.version < 0x20261227u) { outStr(" [legacy C2="); outI64(d.vbusC2Mv); outStr("mV is NOT VBUS]"); }
    outStr(" IBUS="); outI64(d.ibusMa); outStr("mA [PMIC="); outI64(d.ibusPmicMa); outStr(", Tot="); outI64(d.ibusTotalMa); outStr("]");
    outStr(" Pbus="); outFixed2((int32_t)(busPowerMw / 10)); outStr("W");
    outStr(" ICL="); outI64(d.iclUa / 1000); outStr("/"); outI64(d.usbMaxUa / 1000); outStr("mA");
    outStr(" Adapter="); outStr(adapterName(d.adapterType));
    outStr(" ("); outI64(d.adapterType); outStr("/real="); outI64(d.realType); outStr(")\r\n");

    outStr("Counters    : cycles="); outI64(d.cyclesDone);
    outStr(" tx="); outI64(d.txSent);
    outStr(" rx="); outI64(d.rxCount);
    outStr(" sets(sent/ok/fail)="); outI64(d.setsSent); outStr("/"); outI64(d.setsOk); outStr("/"); outI64(d.setsFailed);
    outStr(" timeouts="); outI64(d.timeouts);
    outStr(" rearms="); outI64(d.rearms);
    outStr(" mask="); outHex64(d.validMask);
    outStr("\r\n");

    if (d.setsSent > 0) {
        outStr("Last Write  : op="); outHex64(d.lastSetOp);
        outStr(" prop="); outI64(d.lastSetProp);
        outStr(" val="); outI64(d.lastSetVal);
        outStr(" rc="); outI64(d.lastSetRc);
        outStr("\r\n");
    }
    if (d.setsFailed > 0) {
        outStr("Last Fail   : op="); outHex64(d.lastFailOp);
        outStr(" prop="); outI64(d.lastFailProp);
        outStr(" val="); outI64(d.lastFailVal);
        outStr(" rc="); outI64(d.lastFailRc);
        outStr("\r\n");
    }

    if (d.version >= 0x20261228u) {
        outStr("Dual USB-C  : ucsiReady="); outI64(d.ucsiReady);
        outStr(" ver="); outHex64(d.ucsiVersion);
        outStr(" conns="); outI64(d.ucsiConnectors);
        outStr(" stage="); outI64(d.ucsiStage);
        outStr(" ntfy="); outI64(d.ucsiNotifies);
        outStr(" err="); outI64(d.ucsiErrors);
        outStr(" pan="); outI64(d.panCount);
        outStr("\r\n");
        outStr("USB-C Mux   : GPIO29="); outStr(d.usbMuxPort == 2 ? "C2 (ShortEdge/HIGH)" : (d.usbMuxPort == 1 ? "C1 (LongEdge/LOW)" : "Unmapped"));
        outStr(" mode="); outStr(d.usbMuxOverride == 0 ? "AUTO" : (d.usbMuxOverride == 1 ? "FORCE_C1" : "FORCE_C2"));
        outStr(" switches="); outI64(d.usbMuxSwitches);
        outStr(" ctl="); outHex64(d.gpio29Ctl);
        outStr(" io="); outHex64(d.gpio29Io);
        outStr("\r\n");
        outStr("Ports       : ");
        printPortSummary("C1=", d.portFlags[0], (d.portValidMask & 1u) != 0);
        outStr(" | ");
        printPortSummary("C2=", d.portFlags[1], (d.portValidMask & 2u) != 0);
        outStr("\r\n");
    }
    if (d.version >= 0x2026122Au) {
        outStr("DP AltMode  : qcdxActive="); outI64(d.dpQcdxActive);
        outStr(" queries="); outI64(d.dpQcdxQueryCount);
        outStr(" state="); outI64(d.dpPort0State);
        outStr(" altMode="); outI64(d.dpPort0AltMode);
        outStr(" evRc="); outHex64((uint32_t)d.dpQcdxEventStatus);
        outStr(" irqRc="); outHex64((uint32_t)d.dpQcdxIrqStatus);
        outStr("\r\n");
        outStr("DP USBC_PAN : orient="); outI64(d.dpLastOrient);
        outStr(" mode="); outI64(d.dpLastMode);
        outStr(" dpByte="); outHex64(d.dpLastDpByte);
        outStr(" (pin="); outI64(d.dpLastDpByte & 0x3Fu);
        outStr(" hpd="); outI64((d.dpLastDpByte >> 6) & 1u);
        outStr(" irq="); outI64((d.dpLastDpByte >> 7) & 1u);
        outStr(") raw=");
        for (int i = 0; i < 12; i++) {
            static const char hx[] = "0123456789ABCDEF";
            char b[4] = { hx[(d.panRaw[i] >> 4) & 0xFu], hx[d.panRaw[i] & 0xFu], (i == 11 ? 0 : ' '), 0 };
            outStr(b);
        }
        outStr("\r\n");
        outStr("DP FSA4480  : ok="); outI64(d.dpFsaOk);
        outStr(" id="); outHex64(d.dpFsaId);
        outStr(" sel="); outHex64(d.dpFsaSel);
        outStr(" en="); outHex64(d.dpFsaEn);
        if (d.version >= 0x2026122Du) {
            outStr(" st07="); outHex64(d.dpFsaSt07);
            outStr(" fn12="); outHex64(d.dpFsaFn12);
        }
        outStr(" gpio52="); outHex64(d.dpFsaGpioCtl[0]);
        outStr(" gpio53="); outHex64(d.dpFsaGpioCtl[1]);
        if (d.version >= 0x2026122Eu) {
            outStr(" | C2_FSA: ok="); outI64(d.subFsaOk);
            outStr(" id="); outHex64(d.subFsaId);
            outStr(" sel="); outHex64(d.subFsaSel);
            outStr(" en="); outHex64(d.subFsaEn);
        }
        outStr("\r\n");
        outStr("DP QMP PHY  : map="); outI64(d.dpQmpMapOk);
        outStr(" clks="); outI64(d.dpGccClksOk);
        outStr(" sw="); outI64(d.dpQmpSwitches);
        outStr(" typec="); outI64(d.dpQmpTypec);
        outStr(" mode="); outI64(d.dpQmpPhyMode);
        outStr(" pcs="); outHex64(d.dpQmpPcsStatus);
        outStr(" res="); outHex64(d.dpQmpResult);
        outStr(" | usb2Clk="); outHex64(d.dpUsbClkBefore);
        outStr("->"); outHex64(d.dpUsbClkAfter);
        outStr(" st="); outHex64((uint32_t)d.dpUsbClkStatus);
        outStr("\r\n");
    }
    if (d.version >= 0x2026122Cu) {
        outStr("eUSB2 PTN   : ok="); outI64(d.eusbPtnOk);
        outStr(" mode="); outStr(d.eusbPtnMode ? "MANUAL" : "AUTO");
        outStr(" tunes="); outI64(d.eusbTunes);
        outStr(" [02]="); outHex64(d.eusbPtn02);
        outStr(" [08]="); outHex64(d.eusbPtn08);
        outStr(" [0A]="); outHex64(d.eusbPtn0A);
        outStr(" [0F]="); outHex64(d.eusbPtn0F);
        outStr(" [10]="); outHex64(d.eusbPtn10);
        outStr("\r\n");
        outStr("DWC3 Host   : ok="); outI64(d.dwc3HostOk);
        outStr(" tunes="); outI64(d.dwc3HostTunes);
        if (d.version >= 0x2026122Eu) {
            outStr(" lpm="); outI64(d.dwc3LpmMode);
            outStr(" U2CFG="); outHex64(d.dwc3Usb2Cfg);
            outStr(" GU2="); outHex64(d.dwc3Guctl2);
        }
        outStr(" P1="); outHex64(d.dwc3Portsc1);
        outStr(" P2="); outHex64(d.dwc3Portsc2);
        outStr(" GU1="); outHex64(d.dwc3Guctl1);
        outStr(" GU3="); outHex64(d.dwc3Guctl3);
        outStr(" D010="); outHex64(d.dwc3D010);
        outStr("\r\n");
    }
    if (d.version >= 0x2026122Du) {
        outStr("M31 HS PHY  : ok="); outI64(d.m31Ok);
        outStr(" mode="); outStr(d.m31Mode ? "UEFI" : "ANDROID");
        outStr(" inits="); outI64(d.m31Inits);
        outStr(" refEn="); outHex64(d.tcsrUsb2En);
        outStr(" bcr="); outHex64(d.qusb2Bcr);
        if (d.version >= 0x2026122Eu) {
            outStr(" [00]="); outHex64(d.m31R00);
        }
        outStr(" [3C]="); outHex64(d.m31R3c);
        outStr(" [50]="); outHex64(d.m31R50);
        outStr(" [54]="); outHex64(d.m31R54);
        outStr(" [64]="); outHex64(d.m31R64);
        outStr(" [B8]="); outHex64(d.m31RB8);
        outStr(" [17C]="); outHex64(d.m31R17c);
        outStr("\r\n");
    }

    SYSTEM_POWER_STATUS sps;
    if (GetSystemPowerStatus(&sps)) {
        outStr("Win32 Power : ACLine="); outI64(sps.ACLineStatus);
        outStr(" BatteryFlag="); outI64(sps.BatteryFlag);
        outStr(" LifePercent="); outI64(sps.BatteryLifePercent); outStr("%\r\n");
    }
    return 0;
}

static uint32_t parseU32(const WCHAR *s)
{
    uint32_t v = 0;
    if (s[0] == L'0' && (s[1] == L'x' || s[1] == L'X')) {
        s += 2;
        for (;;) {
            if (*s >= L'0' && *s <= L'9') v = (v << 4) | (uint32_t)(*s - L'0');
            else if (*s >= L'a' && *s <= L'f') v = (v << 4) | (uint32_t)(*s - L'a' + 10);
            else if (*s >= L'A' && *s <= L'F') v = (v << 4) | (uint32_t)(*s - L'A' + 10);
            else break;
            s++;
        }
        return v;
    }
    BOOL neg = FALSE;
    if (*s == L'-') {
        neg = TRUE;
        s++;
    }
    while (*s >= L'0' && *s <= L'9') {
        v = v * 10u + (uint32_t)(*s - L'0');
        s++;
    }
    return neg ? (uint32_t)(-(int32_t)v) : v;
}

static int sendCmd(uint32_t cmd, uint32_t arg0, uint32_t arg1, uint32_t arg2)
{
    HANDLE h = openDiag();
    if (h == INVALID_HANDLE_VALUE) {
        outStr("ERR: Cannot open \\\\.\\Y700AuxBatt\r\n");
        return 1;
    }
    Y700BattCmd c = { cmd, arg0, arg1, arg2 };
    DWORD got = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_Y700_BATT_CMD, &c, sizeof(c), NULL, 0, &got, NULL);
    DWORD err = GetLastError();
    CloseHandle(h);
    if (!ok) {
        outStr("ERR: IOCTL_Y700_BATT_CMD failed, err=");
        outI64((int64_t)err);
        outStr("\r\n");
        return 2;
    }
    outStr("OK: Command applied.\r\n");
    return 0;
}

static int doRawGet(uint32_t op, uint32_t prop)
{
    HANDLE h = openDiag();
    if (h == INVALID_HANDLE_VALUE) {
        outStr("ERR: Cannot open \\\\.\\Y700AuxBatt\r\n");
        return 1;
    }
    Y700BattDiag before;
    RtlZeroMemory(&before, sizeof(before));
    DWORD got = 0;
    DeviceIoControl(h, IOCTL_Y700_BATT_GET_DIAG, NULL, 0, &before, sizeof(before), &got, NULL);

    Y700BattCmd c = { Y700BattCmdRawGet, op, prop, 0 };
    if (!DeviceIoControl(h, IOCTL_Y700_BATT_CMD, &c, sizeof(c), NULL, 0, &got, NULL)) {
        outStr("ERR: RawGet IOCTL failed\r\n");
        CloseHandle(h);
        return 2;
    }

    for (int i = 0; i < 40; i++) {
        Sleep(50);
        Y700BattDiag after;
        RtlZeroMemory(&after, sizeof(after));
        if (DeviceIoControl(h, IOCTL_Y700_BATT_GET_DIAG, NULL, 0, &after, sizeof(after), &got, NULL) &&
            after.rawGetSeq != before.rawGetSeq) {
            CloseHandle(h);
            outStr("RAWGET op="); outHex64(after.rawGetOp);
            outStr(" prop="); outI64(after.rawGetProp);
            outStr(" -> val="); outI64(after.rawGetVal);
            outStr(" ("); outHex64((uint32_t)after.rawGetVal); outStr(")");
            outStr(" rc="); outI64(after.rawGetRc);
            outStr("\r\n");
            return 0;
        }
    }
    CloseHandle(h);
    outStr("ERR: RawGet timed out\r\n");
    return 3;
}

int mainCRTStartup(void)
{
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = 0;

    if (!argv || argc < 2 || CompareStringOrdinal(argv[1], -1, L"status", -1, TRUE) == CSTR_EQUAL) {
        rc = printStatus();
    } else if (CompareStringOrdinal(argv[1], -1, L"install", -1, TRUE) == CSTR_EQUAL && argc >= 3) {
        rc = ensureRootDeviceAndInstall(argv[2]);
    } else if (CompareStringOrdinal(argv[1], -1, L"stage", -1, TRUE) == CSTR_EQUAL && argc >= 3) {
        rc = stageForNextBoot(argv[2]);
    } else if (CompareStringOrdinal(argv[1], -1, L"refresh", -1, TRUE) == CSTR_EQUAL) {
        rc = sendCmd(Y700BattCmdRefresh, 0, 0, 0);
    } else if (CompareStringOrdinal(argv[1], -1, L"rearm", -1, TRUE) == CSTR_EQUAL) {
        rc = sendCmd(Y700BattCmdRearm, 0, 0, 0);
    } else if (CompareStringOrdinal(argv[1], -1, L"bypass", -1, TRUE) == CSTR_EQUAL && argc >= 3) {
        rc = sendCmd(Y700BattCmdSetBypass, parseU32(argv[2]), 0, 0);
    } else if (CompareStringOrdinal(argv[1], -1, L"limit", -1, TRUE) == CSTR_EQUAL && argc >= 3) {
        rc = sendCmd(Y700BattCmdSetLim, parseU32(argv[2]), 0, 0);
    } else if (CompareStringOrdinal(argv[1], -1, L"rawset", -1, TRUE) == CSTR_EQUAL && argc >= 5) {
        rc = sendCmd(Y700BattCmdRawSet, parseU32(argv[2]), parseU32(argv[3]), parseU32(argv[4]));
    } else if (CompareStringOrdinal(argv[1], -1, L"rawget", -1, TRUE) == CSTR_EQUAL && argc >= 4) {
        rc = doRawGet(parseU32(argv[2]), parseU32(argv[3]));
    } else if (CompareStringOrdinal(argv[1], -1, L"mux", -1, TRUE) == CSTR_EQUAL && argc >= 3) {
        uint32_t m = 0;
        if (CompareStringOrdinal(argv[2], -1, L"auto", -1, TRUE) == CSTR_EQUAL) m = 0;
        else m = parseU32(argv[2]);
        rc = sendCmd(Y700BattCmdSetUsbMux, m, 0, 0);
    } else if (CompareStringOrdinal(argv[1], -1, L"eusb", -1, TRUE) == CSTR_EQUAL && argc >= 3) {
        if (CompareStringOrdinal(argv[2], -1, L"auto", -1, TRUE) == CSTR_EQUAL) {
            rc = sendCmd(Y700BattCmdSetEusb, 0, 0, 0);
        } else if (CompareStringOrdinal(argv[2], -1, L"sync", -1, TRUE) == CSTR_EQUAL) {
            rc = sendCmd(Y700BattCmdSetEusb, 2, 0, 0);
        } else if (CompareStringOrdinal(argv[2], -1, L"m31android", -1, TRUE) == CSTR_EQUAL) {
            rc = sendCmd(Y700BattCmdSetEusb, 3, 0, 0);
        } else if (CompareStringOrdinal(argv[2], -1, L"m31uefi", -1, TRUE) == CSTR_EQUAL) {
            rc = sendCmd(Y700BattCmdSetEusb, 3, 1, 0);
        } else if (CompareStringOrdinal(argv[2], -1, L"fsareset", -1, TRUE) == CSTR_EQUAL) {
            rc = sendCmd(Y700BattCmdSetEusb, 4, 0, 0);
        } else if (CompareStringOrdinal(argv[2], -1, L"l1quirk", -1, TRUE) == CSTR_EQUAL) {
            rc = sendCmd(Y700BattCmdSetEusb, 5, 0, 0);
        } else if (CompareStringOrdinal(argv[2], -1, L"nolpm", -1, TRUE) == CSTR_EQUAL) {
            rc = sendCmd(Y700BattCmdSetEusb, 5, 1, 0);
        } else if (CompareStringOrdinal(argv[2], -1, L"susphy", -1, TRUE) == CSTR_EQUAL) {
            rc = sendCmd(Y700BattCmdSetEusb, 5, 2, 0);
        } else if (CompareStringOrdinal(argv[2], -1, L"slpm", -1, TRUE) == CSTR_EQUAL) {
            rc = sendCmd(Y700BattCmdSetEusb, 5, 3, 0);
        } else {
            rc = sendCmd(Y700BattCmdSetEusb, 1, parseU32(argv[2]), 0);
        }
    } else {
        outStr("Usage: Y700BattCtl.exe [status | install <inf> | stage <inf> | refresh | rearm | bypass <0|1> | limit <0|55..100> | mux <auto|1|2> | eusb <auto|sync|m31android|m31uefi|fsareset|l1quirk|nolpm|susphy|slpm|0xNN> | rawget <op> <prop> | rawset <op> <prop> <val>]\r\n");
        rc = 1;
    }

    if (argv) LocalFree(argv);
    ExitProcess((UINT)rc);
    return rc;
}
