/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <shellapi.h>
#include <setupapi.h>
#include <newdev.h>
#include "api.h"

/* {e0cbf06c-cd8b-4647-bb8a-263b43f0f974} = Bluetooth Device Setup Class */
static const GUID kGuidBluetooth = {
    0xe0cbf06c, 0xcd8b, 0x4647, { 0xbb, 0x8a, 0x26, 0x3b, 0x43, 0xf0, 0xf9, 0x74 }
};
static const WCHAR kHwIdMulti[] = L"ROOT\\Y700BT\0";

static Y7BtStatus gSt;
static char gLine[512];

static void print(const char *s) {
    DWORD n = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &n, NULL);
}

static void print_n(const char *s, DWORD len) {
    DWORD n = 0;
    if (len) WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, len, &n, NULL);
}

static int find_existing_root_bt(HDEVINFO *outSet, SP_DEVINFO_DATA *outData) {
    HDEVINFO set = SetupDiGetClassDevsW(&kGuidBluetooth, L"ROOT", NULL, 0);
    if (set == INVALID_HANDLE_VALUE) return 0;
    SP_DEVINFO_DATA did;
    for (DWORD i = 0;; ++i) {
        did.cbSize = sizeof(did);
        if (!SetupDiEnumDeviceInfo(set, i, &did)) break;
        WCHAR hw[256] = { 0 };
        if (SetupDiGetDeviceRegistryPropertyW(set, &did, SPDRP_HARDWAREID, NULL,
                                              (PBYTE)hw, sizeof(hw), NULL)) {
            if (lstrcmpiW(hw, L"ROOT\\Y700BT") == 0) {
                *outSet = set;
                *outData = did;
                return 1;
            }
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return 0;
}

static int do_uninstall(void) {
    int removed = 0;
    for (;;) {
        HDEVINFO set = INVALID_HANDLE_VALUE;
        SP_DEVINFO_DATA did;
        if (!find_existing_root_bt(&set, &did)) break;
        BOOL ok = SetupDiCallClassInstaller(DIF_REMOVE, set, &did);
        DWORD err = GetLastError();
        SetupDiDestroyDeviceInfoList(set);
        if (!ok) {
            wsprintfA(gLine, "DIF_REMOVE failed (0x%08lx)\r\n", err);
            print(gLine);
            return 2;
        }
        removed++;
    }
    wsprintfA(gLine, "Removed %d ROOT\\Y700BT devnode(s).\r\n", removed);
    print(gLine);
    return 0;
}

static int do_install(const WCHAR *infPath) {
    HDEVINFO set = INVALID_HANDLE_VALUE;
    SP_DEVINFO_DATA did;
    if (find_existing_root_bt(&set, &did)) {
        SetupDiDestroyDeviceInfoList(set);
        print("ROOT\\Y700BT already exists; updating driver in-place...\r\n");
    } else {
        set = SetupDiCreateDeviceInfoList(&kGuidBluetooth, NULL);
        if (set == INVALID_HANDLE_VALUE) {
            wsprintfA(gLine, "SetupDiCreateDeviceInfoList failed (0x%08lx)\r\n", GetLastError());
            print(gLine);
            return 2;
        }
        did.cbSize = sizeof(did);
        if (!SetupDiCreateDeviceInfoW(set, L"Y700BT", &kGuidBluetooth,
                                      L"Y700 TB322FU WCN7860 Bluetooth 5.4",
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
        print("Registered ROOT\\Y700BT devnode.\r\n");
    }

    BOOL reboot = FALSE;
    if (!UpdateDriverForPlugAndPlayDevicesW(NULL, L"ROOT\\Y700BT", infPath, INSTALLFLAG_FORCE, &reboot)) {
        wsprintfA(gLine, "UpdateDriverForPlugAndPlayDevicesW failed (0x%08lx)\r\n", GetLastError());
        print(gLine);
        return 3;
    }
    wsprintfA(gLine, "Installed Y700Bt driver OK (rebootRequired=%d).\r\n", reboot ? 1 : 0);
    print(gLine);
    return 0;
}

static int do_status(void) {
    HANDLE h = CreateFileW(Y700_BT_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        wsprintfA(gLine, "CreateFile(\\\\.\\Y700BtDiag) failed (0x%08lx). Is Y700Bt driver loaded?\r\n", GetLastError());
        print(gLine);
        return 3;
    }
    DWORD got = 0;
    if (!DeviceIoControl(h, IOCTL_Y700_BT_STATUS, NULL, 0, &gSt, sizeof(gSt), &got, NULL)) {
        wsprintfA(gLine, "DeviceIoControl failed (0x%08lx)\r\n", GetLastError());
        print(gLine);
        CloseHandle(h);
        return 3;
    }
    CloseHandle(h);
    if (gSt.log_len > Y7BT_LOG_CAP) gSt.log_len = Y7BT_LOG_CAP;
    print_n(gSt.log, gSt.log_len);
    wsprintfA(gLine,
              "\r\n=== Y700 BLUETOOTH STATUS ===\r\n"
              "ready=%u boot_rc=%d boot_step=%d baud=%u soc=0x%08X rom=0x%04X board=0x%04X\r\n"
              "bd_addr=%02X:%02X:%02X:%02X:%02X:%02X build=\"%s\"\r\n"
              "BthX: getVer=%u setVer=%u queryCaps=%u\r\n"
              "HCI: txCmd=%lu txAcl=%lu rxEvt=%lu rxAcl=%lu | txB=%lu rxB=%lu drops=%lu\r\n",
              gSt.ready, gSt.boot_rc, gSt.boot_step, gSt.baud, gSt.soc_ver, gSt.rom_ver, gSt.board_id,
              gSt.bd_addr[0], gSt.bd_addr[1], gSt.bd_addr[2], gSt.bd_addr[3], gSt.bd_addr[4], gSt.bd_addr[5],
              gSt.build_info, gSt.bthx_get_ver, gSt.bthx_set_ver, gSt.bthx_query_caps,
              (ULONG)gSt.tx_cmds, (ULONG)gSt.tx_acls,
              (ULONG)gSt.rx_events, (ULONG)gSt.rx_acls,
              (ULONG)gSt.tx_bytes, (ULONG)gSt.rx_bytes,
              (ULONG)gSt.rx_drops);
    print(gLine);
    return gSt.ready ? 0 : 1;
}

void __cdecl mainCRTStartup(void) {
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = 0;
    if (argv && argc >= 2) {
        if (lstrcmpiW(argv[1], L"install") == 0) {
            const WCHAR *inf = (argc >= 3) ? argv[2] : L"C:\\Y700Bt\\Bt\\Y700Bt.inf";
            rc = do_install(inf);
        } else if (lstrcmpiW(argv[1], L"uninstall") == 0) {
            rc = do_uninstall();
        } else {
            rc = do_status();
        }
    } else {
        rc = do_status();
    }
    ExitProcess((UINT)rc);
}
