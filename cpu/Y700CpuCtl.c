/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <shellapi.h>
#include "api.h"

static Y7ScmiStatus gSt;
static char gBuf[512];

static void print(const char *s) {
    DWORD n = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &n, NULL);
}

static unsigned parse_u32(const WCHAR *s) {
    unsigned v = 0;
    while (*s >= L'0' && *s <= L'9') { v = v * 10u + (unsigned)(*s - L'0'); s++; }
    return v;
}

static void print_status(const Y7ScmiStatus *s) {
    wsprintfA(gBuf,
              "=== SM8750 SCMI PERF CPU STATUS ===\r\n"
              "ready=%u probe_err=%d base_ver=0x%X perf_ver=0x%X domains=%u\r\n",
              s->ready, s->probe_err, s->base_ver, s->perf_ver, s->num_domains);
    print(gBuf);
    for (unsigned d = 0; d < 2; ++d) {
        const Y7ScmiDomainInfo *dm = &s->dom[d];
        wsprintfA(gBuf,
                  "Domain %u (%s): count=%u cur=[%u] %u MHz (boot: %u -> %u MHz, rc=%d) limits=[%u..%u] sustained=%u MHz\r\n",
                  d, dm->name[0] ? dm->name : (d == 0 ? "Perf CPU0-5" : "Prime CPU6-7"),
                  dm->count, dm->cur_index, dm->cur_khz / 1000u,
                  s->boot_before_khz[d] / 1000u, s->boot_after_khz[d] / 1000u, s->boot_rc[d],
                  dm->min_limit_idx, dm->max_limit_idx, dm->sustained_khz / 1000u);
        print(gBuf);
        if (dm->count > 0) {
            wsprintfA(gBuf, "  OPPs (MHz): min=%u  mid=%u  max=%u\r\n",
                      dm->levels_khz[0] / 1000u,
                      dm->levels_khz[dm->count / 2] / 1000u,
                      dm->levels_khz[dm->count - 1] / 1000u);
            print(gBuf);
        }
    }
}

void __cdecl mainCRTStartup(void) {
    HANDLE h = CreateFileW(Y700_SCMI_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        wsprintfA(gBuf, "CreateFile(\\\\.\\Y700ScmiPerf) failed (0x%08lx)\r\n", GetLastError());
        print(gBuf);
        ExitProcess(3);
    }

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    DWORD got = 0;
    if (argv && argc >= 2 && (lstrcmpiW(argv[1], L"max") == 0 || lstrcmpiW(argv[1], L"balanced") == 0 || lstrcmpiW(argv[1], L"set") == 0)) {
        Y7ScmiSetReq req = { 0xFFFFFFFFu, 0xFFFFFFFFu };
        if (lstrcmpiW(argv[1], L"balanced") == 0) {
            req.level_index = 0xFFFFFFFEu;
        } else if (lstrcmpiW(argv[1], L"set") == 0 && argc >= 4) {
            req.domain = parse_u32(argv[2]);
            req.level_index = parse_u32(argv[3]);
        }
        if (!DeviceIoControl(h, IOCTL_Y700_SCMI_SET, &req, sizeof(req), &gSt, sizeof(gSt), &got, NULL)) {
            wsprintfA(gBuf, "IOCTL_Y700_SCMI_SET failed (0x%08lx)\r\n", GetLastError());
            print(gBuf);
            CloseHandle(h);
            ExitProcess(2);
        }
        print_status(&gSt);
    } else {
        if (!DeviceIoControl(h, IOCTL_Y700_SCMI_STATUS, NULL, 0, &gSt, sizeof(gSt), &got, NULL)) {
            wsprintfA(gBuf, "IOCTL_Y700_SCMI_STATUS failed (0x%08lx)\r\n", GetLastError());
            print(gBuf);
            CloseHandle(h);
            ExitProcess(2);
        }
        print_status(&gSt);
    }
    CloseHandle(h);
    ExitProcess(gSt.ready ? 0 : 1);
}
