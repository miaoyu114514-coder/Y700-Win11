/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <shellapi.h>
#include <setupapi.h>
#include <newdev.h>
#include "../../drivers/common/api.h"

/* {4d36e97d-e325-11ce-bfc1-08002be10318} = System Device Setup Class */
static const GUID kGuidSystem = {
    0x4d36e97d, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 }
};
static const GUID kLightGuid = Y_LIGHT_GUID;
static const WCHAR kHwIdMulti[] = L"ROOT\\Y700BRIGHT\0";

static char gLine[512];
static BYTE gDetailBuf[1024];

static void print(const char *s) {
    DWORD n = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &n, NULL);
}

static int find_existing_root_bright(HDEVINFO *outSet, SP_DEVINFO_DATA *outData) {
    HDEVINFO set = SetupDiGetClassDevsW(&kGuidSystem, L"ROOT", NULL, 0);
    if (set == INVALID_HANDLE_VALUE) return 0;
    SP_DEVINFO_DATA did;
    for (DWORD i = 0;; ++i) {
        did.cbSize = sizeof(did);
        if (!SetupDiEnumDeviceInfo(set, i, &did)) break;
        WCHAR hw[256] = { 0 };
        if (SetupDiGetDeviceRegistryPropertyW(set, &did, SPDRP_HARDWAREID, NULL,
                                              (PBYTE)hw, sizeof(hw), NULL)) {
            if (lstrcmpiW(hw, L"ROOT\\Y700BRIGHT") == 0) {
                *outSet = set;
                *outData = did;
                return 1;
            }
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return 0;
}

static int do_install(const WCHAR *infPath) {
    HDEVINFO set = INVALID_HANDLE_VALUE;
    SP_DEVINFO_DATA did;
    if (find_existing_root_bright(&set, &did)) {
        SetupDiDestroyDeviceInfoList(set);
        print("ROOT\\Y700BRIGHT already exists; updating driver in-place...\r\n");
    } else {
        set = SetupDiCreateDeviceInfoList(&kGuidSystem, NULL);
        if (set == INVALID_HANDLE_VALUE) {
            wsprintfA(gLine, "SetupDiCreateDeviceInfoList failed (0x%08lx)\r\n", GetLastError());
            print(gLine);
            return 2;
        }
        did.cbSize = sizeof(did);
        if (!SetupDiCreateDeviceInfoW(set, L"Y700BRIGHT", &kGuidSystem,
                                      L"Y700 TB322FU AW99706A Screen Brightness Bridge",
                                      NULL, DICD_GENERATE_ID, &did)) {
            wsprintfA(gLine, "SetupDiCreateDeviceInfoW failed (0x%08lx)\r\n", GetLastError());
            print(gLine);
            SetupDiDestroyDeviceInfoList(set);
            return 2;
        }
        if (!SetupDiSetDeviceRegistryPropertyW(set, &did, SPDRP_HARDWAREID,
                                               (const BYTE *)kHwIdMulti, sizeof(kHwIdMulti))) {
            wsprintfA(gLine, "SetupDiSetDeviceRegistryPropertyW failed (0x%08lx)\r\n", GetLastError());
            print(gLine);
            SetupDiDestroyDeviceInfoList(set);
            return 2;
        }
        if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, &did)) {
            wsprintfA(gLine, "DIF_REGISTERDEVICE failed (0x%08lx)\r\n", GetLastError());
            print(gLine);
            SetupDiDestroyDeviceInfoList(set);
            return 2;
        }
        SetupDiDestroyDeviceInfoList(set);
        print("Registered ROOT\\Y700BRIGHT devnode.\r\n");
    }

    BOOL reboot = FALSE;
    if (!UpdateDriverForPlugAndPlayDevicesW(NULL, L"ROOT\\Y700BRIGHT", infPath, INSTALLFLAG_FORCE, &reboot)) {
        wsprintfA(gLine, "UpdateDriverForPlugAndPlayDevicesW failed (0x%08lx)\r\n", GetLastError());
        print(gLine);
        return 3;
    }
    wsprintfA(gLine, "Installed Y700AuxBright driver OK (rebootRequired=%d).\r\n", reboot ? 1 : 0);
    print(gLine);
    return 0;
}

static int do_probe_or_set(ULONG cmd, ULONG val) {
    HDEVINFO set = SetupDiGetClassDevsW(&kLightGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        print("SetupDiGetClassDevsW(Y_LIGHT_GUID) failed.\r\n");
        return 3;
    }
    SP_DEVICE_INTERFACE_DATA ifd;
    ifd.cbSize = sizeof(ifd);
    if (!SetupDiEnumDeviceInterfaces(set, NULL, &kLightGuid, 0, &ifd)) {
        wsprintfA(gLine, "No active Y_LIGHT_GUID interface (0x%08lx).\r\n", GetLastError());
        print(gLine);
        SetupDiDestroyDeviceInfoList(set);
        return 3;
    }
    PSP_DEVICE_INTERFACE_DETAIL_DATA_W det = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)gDetailBuf;
    det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
    if (!SetupDiGetDeviceInterfaceDetailW(set, &ifd, det, sizeof(gDetailBuf), NULL, NULL)) {
        SetupDiDestroyDeviceInfoList(set);
        return 3;
    }
    SetupDiDestroyDeviceInfoList(set);

    HANDLE h = CreateFileW(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        wsprintfA(gLine, "CreateFile(Y_LIGHT_GUID) failed (0x%08lx).\r\n", GetLastError());
        print(gLine);
        return 3;
    }

    Request req;
    req.version = Y_VERSION;
    req.command = cmd;
    req.value = val;
    Diagnostics d;
    DWORD got = 0;
    for (unsigned i = 0; i < sizeof(d); i++) ((BYTE *)&d)[i] = 0;

    BOOL ok = DeviceIoControl(h, Y_CONTROL, &req, sizeof(req), &d, sizeof(d), &got, NULL);
    DWORD err = GetLastError();
    CloseHandle(h);
    if (!ok) {
        wsprintfA(gLine, "DeviceIoControl(Y_CONTROL) failed (0x%08lx).\r\n", err);
        print(gLine);
        return 3;
    }

    wsprintfA(gLine,
              "AW99706A: res=%u chipId=0x%02X hwLevel=%u prev=%u pct=%u wmiEvents=%u good=%u bad=%u lines=0x%X\r\n",
              d.result, (unsigned)d.id[0], d.level, d.previous, d.contacts, d.reports, d.good, d.bad, d.levels);
    print(gLine);
    return d.result == Y_OK ? 0 : 4;
}

static unsigned parse_u32(const WCHAR *s) {
    unsigned v = 0;
    while (*s >= L'0' && *s <= L'9') { v = v * 10u + (unsigned)(*s - L'0'); s++; }
    return v;
}

void mainCRTStartup(void) {
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = 0;
    if (argv && argc >= 3 && lstrcmpiW(argv[1], L"install") == 0) {
        rc = do_install(argv[2]);
    } else if (argv && argc >= 3 && lstrcmpiW(argv[1], L"level") == 0) {
        rc = do_probe_or_set(Y_LEVEL, parse_u32(argv[2]));
    } else {
        rc = do_probe_or_set(Y_PROBE, 0);
    }
    ExitProcess((UINT)rc);
}
