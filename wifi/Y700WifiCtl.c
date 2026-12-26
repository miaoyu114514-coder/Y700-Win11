/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <winioctl.h>
#include "api.h"

static Y7WifiResponse gResp;
static char gLine[512];

static void print(const char *s) {
    DWORD n = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &n, NULL);
}

static void print_n(const char *s, DWORD len) {
    DWORD n = 0;
    if (len) WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, len, &n, NULL);
}

static int equal(const WCHAR *a, const WCHAR *b) { return !lstrcmpiW(a, b); }

static int parse_u32(const WCHAR *s, uint32_t *out) {
    uint32_t v = 0;
    if (!*s) return 0;
    while (*s) {
        if (*s < L'0' || *s > L'9') return 0;
        v = v * 10u + (uint32_t)(*s++ - L'0');
    }
    *out = v;
    return 1;
}

static uint32_t wstr_to_utf8(const WCHAR *ws, char *dst, uint32_t cap) {
    if (!ws || !*ws || cap < 2) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, dst, (int)cap, NULL, NULL);
    if (n <= 1) return 0;
    return (uint32_t)(n - 1);
}

static int usage(void) {
    print("Y700 TB322FU WCN7860 Wi-Fi 7 NDIS Control Tool (ARM64)\r\n"
          "  Y700WifiCtl survey                     Level 1 read-only survey\r\n"
          "  Y700WifiCtl up [gen] [stop]            Level 2+3 bring-up\r\n"
          "  Y700WifiCtl boot                       Level 2-5 (MHI + QMI WLFW)\r\n"
          "  Y700WifiCtl scan                       Level 2-6 (WMI passive scan)\r\n"
          "  Y700WifiCtl join <SSID> [PASS] [phy]   Join Wi-Fi (phy: 0=legacy, 1=HT, 2=VHT)\r\n"
          "  Y700WifiCtl leave                      Disconnect Wi-Fi\r\n"
          "  Y700WifiCtl down                       Power down radio\r\n"
          "  Y700WifiCtl status                     Current state & RX/TX counters\r\n");
    return 2;
}

static int fail(const char *api, DWORD err) {
    wsprintfA(gLine, "%s failed (0x%08lx). Check elevation and Y700Wifi NDIS driver status.\r\n", api, err);
    print(gLine);
    return 3;
}

static int run(int argc, WCHAR **argv) {
    if (argc < 2 || argc > 5) return usage();
    Y7WifiRequest req;
    SecureZeroMemory(&req, sizeof(req));
    req.version = Y700_WIFI_ABI_VERSION;
    req.arg0 = 2;

    if (equal(argv[1], L"survey")) req.command = Y7WIFI_CMD_SURVEY;
    else if (equal(argv[1], L"up")) {
        req.command = Y7WIFI_CMD_UP;
        if (argc >= 3 && !parse_u32(argv[2], &req.arg0)) return usage();
        if (argc == 4 && !parse_u32(argv[3], &req.arg1)) return usage();
    } else if (equal(argv[1], L"boot")) req.command = Y7WIFI_CMD_BOOT;
    else if (equal(argv[1], L"scan")) req.command = Y7WIFI_CMD_SCAN;
    else if (equal(argv[1], L"leave")) req.command = Y7WIFI_CMD_LEAVE;
    else if (equal(argv[1], L"down")) req.command = Y7WIFI_CMD_DOWN;
    else if (equal(argv[1], L"status")) req.command = Y7WIFI_CMD_STATUS;
    else if (equal(argv[1], L"join")) {
        if (argc < 3 || argc > 5) return usage();
        req.command = Y7WIFI_CMD_JOIN;
        req.arg0 = 0; /* default legacy phy for max compatibility, override with arg 4 */
        req.ssid_len = wstr_to_utf8(argv[2], req.ssid, 33);
        if (!req.ssid_len || req.ssid_len > 32) { print("Invalid SSID length (1..32)\r\n"); return 2; }
        if (argc >= 4) {
            req.pass_len = wstr_to_utf8(argv[3], req.pass, 65);
            if (req.pass_len > 0 && req.pass_len < 8) { print("Invalid WPA2 passphrase (8..64 chars)\r\n"); return 2; }
        }
        if (argc == 5 && !parse_u32(argv[4], &req.arg0)) return usage();
    } else {
        return usage();
    }

    HANDLE h = CreateFileW(Y700_WIFI_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return fail("CreateFile(\\\\.\\Y700Wifi)", GetLastError());

    DWORD got = 0;
    if (!DeviceIoControl(h, IOCTL_Y700_WIFI_CMD, &req, sizeof(req), &gResp, sizeof(gResp), &got, NULL)) {
        DWORD err = GetLastError();
        CloseHandle(h);
        return fail("DeviceIoControl", err);
    }
    CloseHandle(h);
    if (got != sizeof(gResp) || gResp.version != Y700_WIFI_ABI_VERSION) {
        return fail("ABI mismatch", got);
    }

    if (gResp.log_len > Y7WIFI_LOG_CAP) gResp.log_len = Y7WIFI_LOG_CAP;
    print_n(gResp.log, gResp.log_len);
    wsprintfA(gLine,
              "\r\n=== SUMMARY ===\r\n"
              "rc=%d step=%d powered=%u link_up=%u fw_ready=%u assoc=%u auth=%u scans=%u\r\n"
              "endpoint=%08X bar0=0x%08X%08X (%u KiB) chip=0x%X fw=0x%08X\r\n"
              "mac=%02X:%02X:%02X:%02X:%02X:%02X bssid=%02X:%02X:%02X:%02X:%02X:%02X\r\n"
              "DP: rx=%u tx=%u eapol=%u | MHI st=%08X ee=%08X\r\n",
              gResp.rc, gResp.step, gResp.powered, gResp.link_up, gResp.fw_ready,
              gResp.associated, gResp.authorized, gResp.scan_count,
              gResp.endpoint_id, (unsigned)(gResp.bar0_addr >> 32), (unsigned)(gResp.bar0_addr & 0xffffffffu),
              gResp.bar0_bytes / 1024u, gResp.chip_id, gResp.fw_version,
              gResp.mac[0], gResp.mac[1], gResp.mac[2], gResp.mac[3], gResp.mac[4], gResp.mac[5],
              gResp.bssid[0], gResp.bssid[1], gResp.bssid[2], gResp.bssid[3], gResp.bssid[4], gResp.bssid[5],
              gResp.rx_frames, gResp.tx_frames, gResp.rx_eapol, gResp.mhi_status, gResp.bhi_execenv);
    print(gLine);
    return gResp.rc ? 4 : 0;
}

void entry(void) {
    int argc = 0;
    WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = argv ? run(argc, argv) : 2;
    if (argv) LocalFree(argv);
    ExitProcess((UINT)rc);
}
