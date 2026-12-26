/* SPDX-License-Identifier: MIT */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <stdint.h>
#include "NativeAdrenoABI.h"
#include "AdrenoPM4.h"

#define IOCTL_Y700_A830(m)    (((0x22u) << 16) | ((0x800u + (m)) << 2))
#define IOCTL_Y700_A830_DIAG  (((0x22u) << 16) | (0x900u << 2))

typedef struct {
    uint32_t ready;
    uint32_t running;
    uint32_t worker_done;
    int32_t  start_rc;
    uint32_t fail_stage;
    uint32_t fail_step;
    uint32_t fail_reason;
    int32_t  fail_ior;
    uint64_t fail_reg;
    uint64_t fail_val;
    uint64_t fail_exp;
    uint32_t log_len;
    char     log[16384];
} Y700A830DiagOut;

static Y700A830DiagOut gDiag;
static char gLine[512];

static void print(const char *s) {
    DWORD n = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &n, NULL);
}

static void print_n(const char *s, DWORD len) {
    DWORD n = 0;
    if (len) WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, len, &n, NULL);
}

extern "C" void *memset(void *dst, int c, size_t n) {
    unsigned char *p = (unsigned char *)dst;
    while (n--) *p++ = (unsigned char)c;
    return dst;
}

static uint32_t pm4_type7(uint32_t opcode, uint32_t count) {
    uint32_t hdr = 0;
    AdrenoPM4Type7(opcode, count, &hdr);
    return hdr;
}

extern "C" void __cdecl mainCRTStartup(void) {
    HANDLE h = CreateFileW(L"\\\\.\\Y700A830", GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        wsprintfA(gLine, "CreateFile(\\\\.\\Y700A830) failed (err=%lu). Is Y700A830 service running?\r\n", GetLastError());
        print(gLine);
        ExitProcess(3);
    }

    DWORD got = 0;
    if (DeviceIoControl(h, IOCTL_Y700_A830_DIAG, NULL, 0, &gDiag, sizeof(gDiag), &got, NULL)) {
        if (gDiag.log_len > sizeof(gDiag.log)) gDiag.log_len = sizeof(gDiag.log);
        print("=== Y700A830 KERNEL LOG ===\r\n");
        print_n(gDiag.log, gDiag.log_len);
        wsprintfA(gLine,
                  "\r\n=== Y700A830 DIAG ===\r\n"
                  "ready=%u running=%u worker_done=%u start_rc=%d\r\n"
                  "fail: stage=%u step=%u reason=%u ior=%d reg=0x%08lX val=0x%08lX exp=0x%08lX\r\n",
                  gDiag.ready, gDiag.running, gDiag.worker_done, gDiag.start_rc,
                  gDiag.fail_stage, gDiag.fail_step, gDiag.fail_reason, gDiag.fail_ior,
                  (ULONG)gDiag.fail_reg, (ULONG)gDiag.fail_val, (ULONG)gDiag.fail_exp);
        print(gLine);
    }

    if (!gDiag.ready) {
        print("GPU not ready yet; skipping hardware PM4 submission test.\r\n");
        CloseHandle(h);
        ExitProcess(2);
    }

    struct NativeAdrenoAbiParams params;
    ZeroMemory(&params, sizeof(params));
    params.abi_version = NativeAdrenoAbiVersion;
    if (!DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodQuery),
                         &params, sizeof(params), &params, sizeof(params), &got, NULL)) {
        wsprintfA(gLine, "Query ABI failed (err=%lu)\r\n", GetLastError());
        print(gLine);
        CloseHandle(h);
        ExitProcess(4);
    }
    wsprintfA(gLine, "ABI v%u: input_bits=%u output_bits=%u flags=0x%X max_bo=%u MiB\r\n",
              params.abi_version, params.input_bits, params.output_bits, params.flags,
              (unsigned)(params.max_bo_bytes >> 20));
    print(gLine);

    struct NativeAdrenoAbiDeviceInfo info;
    ZeroMemory(&info, sizeof(info));
    if (!DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodGetDeviceInfo),
                         NULL, 0, &info, sizeof(info), &got, NULL)) {
        wsprintfA(gLine, "GetDeviceInfo failed (err=%lu)\r\n", GetLastError());
        print(gLine);
        CloseHandle(h);
        ExitProcess(4);
    }
    wsprintfA(gLine,
              "DeviceInfo: chip_id=0x%08X gmem=%u KiB ubwc=%u highest_bank=%u flags=0x%X\r\n"
              "  va_start=0x%08lX%08lX va_size=0x%08lX%08lX\r\n",
              info.chip_id, info.gmem_bytes >> 10, info.ubwc_version, info.highest_bank_bit, info.flags,
              (ULONG)(info.va_start >> 32), (ULONG)info.va_start,
              (ULONG)(info.va_size >> 32), (ULONG)info.va_size);
    print(gLine);

    struct NativeAdrenoAbiTimestamp ts1 = { 0 }, ts2 = { 0 };
    DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodGetTimestamp), NULL, 0, &ts1, sizeof(ts1), &got, NULL);
    Sleep(10);
    DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodGetTimestamp), NULL, 0, &ts2, sizeof(ts2), &got, NULL);
    wsprintfA(gLine, "GPU Always-On Counter: t1=0x%08lX%08lX t2=0x%08lX%08lX (delta=%lu ticks)\r\n",
              (ULONG)(ts1.ticks >> 32), (ULONG)ts1.ticks,
              (ULONG)(ts2.ticks >> 32), (ULONG)ts2.ticks,
              (ULONG)(ts2.ticks - ts1.ticks));
    print(gLine);

    /* ---- LIVE HARDWARE GPU PM4 EXECUTION TEST ---- */
    print("\r\n=== LIVE ADRENO 830 PM4 HARDWARE TEST ===\r\n");
    struct NativeAdrenoAbiBoAlloc allocReq = { 4096, 12, 0 };
    struct NativeAdrenoAbiBoAllocReply dataBo = { 0 }, ibBo = { 0 };
    if (!DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodBoAlloc), &allocReq, sizeof(allocReq), &dataBo, sizeof(dataBo), &got, NULL) ||
        !DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodBoAlloc), &allocReq, sizeof(allocReq), &ibBo, sizeof(ibBo), &got, NULL)) {
        wsprintfA(gLine, "BoAlloc failed (err=%lu)\r\n", GetLastError());
        print(gLine);
        CloseHandle(h);
        ExitProcess(5);
    }

    uint64_t dataIova = info.va_start + 0x100000ULL;
    uint64_t ibIova   = info.va_start + 0x104000ULL;
    struct NativeAdrenoAbiBoMap mapData = { dataBo.handle, dataIova, 3 /* R|W */, 0, 2, 0 };
    struct NativeAdrenoAbiBoMap mapIb   = { ibBo.handle,   ibIova,   1 /* R */,   0, 2, 0 };
    struct NativeAdrenoAbiBoMapReply mapRep = { 0 };
    if (!DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodBoMap), &mapData, sizeof(mapData), &mapRep, sizeof(mapRep), &got, NULL) ||
        !DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodBoMap), &mapIb, sizeof(mapIb), &mapRep, sizeof(mapRep), &got, NULL)) {
        wsprintfA(gLine, "BoMap failed (err=%lu)\r\n", GetLastError());
        print(gLine);
        CloseHandle(h);
        ExitProcess(5);
    }

    struct NativeAdrenoAbiBoCpuMap cmapReq;
    uint64_t mapOut[2] = { 0, 0 };
    cmapReq.handle = dataBo.handle;
    if (!DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodBoCpuMap), &cmapReq, sizeof(cmapReq), mapOut, sizeof(mapOut), &got, NULL)) {
        wsprintfA(gLine, "BoCpuMap(data) failed (err=%lu)\r\n", GetLastError());
        print(gLine);
        CloseHandle(h);
        ExitProcess(5);
    }
    volatile uint32_t *dataPtr = (volatile uint32_t *)(uintptr_t)mapOut[0];

    cmapReq.handle = ibBo.handle;
    if (!DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodBoCpuMap), &cmapReq, sizeof(cmapReq), mapOut, sizeof(mapOut), &got, NULL)) {
        wsprintfA(gLine, "BoCpuMap(ib) failed (err=%lu)\r\n", GetLastError());
        print(gLine);
        CloseHandle(h);
        ExitProcess(5);
    }
    volatile uint32_t *ibPtr = (volatile uint32_t *)(uintptr_t)mapOut[0];

    /* Seed data buffer with sentinel from CPU */
    dataPtr[0] = 0x11111111u;
    dataPtr[1] = 0x22222222u;

    /* Emit real Adreno Gen8 PM4 CP_MEM_WRITE (0x3D) + CP_WAIT_MEM_WRITES (0x12) */
    uint32_t n = 0;
    ibPtr[n++] = pm4_type7(0x3Du, 3u);
    ibPtr[n++] = (uint32_t)(dataIova & 0xFFFFFFFFu);
    ibPtr[n++] = (uint32_t)(dataIova >> 32);
    ibPtr[n++] = 0xCAFEBABEu;

    uint64_t dst1 = dataIova + 4u;
    ibPtr[n++] = pm4_type7(0x3Du, 3u);
    ibPtr[n++] = (uint32_t)(dst1 & 0xFFFFFFFFu);
    ibPtr[n++] = (uint32_t)(dst1 >> 32);
    ibPtr[n++] = 0x8750A830u;

    ibPtr[n++] = pm4_type7(0x12u, 0u); /* CP_WAIT_MEM_WRITES */
    MemoryBarrier();

    static struct NativeAdrenoAbiSubmit sub;
    ZeroMemory(&sub, sizeof(sub));
    sub.buffer_count = 1;
    sub.queue = 0;
    sub.buffers[0].handle = ibBo.handle;
    sub.buffers[0].iova   = ibIova;
    sub.buffers[0].bytes  = (uint64_t)n * 4u;

    struct NativeAdrenoAbiSubmitReply subRep = { 0 };
    if (!DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodSubmit), &sub, sizeof(sub), &subRep, sizeof(subRep), &got, NULL)) {
        wsprintfA(gLine, "GPU Submit failed (err=%lu)\r\n", GetLastError());
        print(gLine);
        CloseHandle(h);
        ExitProcess(6);
    }
    wsprintfA(gLine, "Submitted PM4 IB (%u dwords) -> fence=%lu\r\n", n, (ULONG)subRep.fence);
    print(gLine);

    struct NativeAdrenoAbiWaitFence wf = { subRep.fence, 2000000000ULL };
    if (!DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodWaitFence), &wf, sizeof(wf), NULL, 0, &got, NULL)) {
        wsprintfA(gLine, "WaitFence failed (err=%lu)\r\n", GetLastError());
        print(gLine);
        CloseHandle(h);
        ExitProcess(6);
    }
    MemoryBarrier();
    uint32_t v0 = dataPtr[0];
    uint32_t v1 = dataPtr[1];
    wsprintfA(gLine, "GPU Fence Retired! Readback: [0]=0x%08X [1]=0x%08X (expect 0xCAFEBABE, 0x8750A830) -> %s\r\n",
              v0, v1, (v0 == 0xCAFEBABEu && v1 == 0x8750A830u) ? "PASS!!" : "MISMATCH");
    print(gLine);

    /* Cleanly free BOs (driver also unmaps user MDLs) */
    struct NativeAdrenoAbiBoFree fr = { ibBo.handle };
    DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodBoFree), &fr, sizeof(fr), NULL, 0, &got, NULL);
    fr.handle = dataBo.handle;
    DeviceIoControl(h, IOCTL_Y700_A830(NativeAdrenoMethodBoFree), &fr, sizeof(fr), NULL, 0, &got, NULL);
    CloseHandle(h);
    ExitProcess((v0 == 0xCAFEBABEu && v1 == 0x8750A830u) ? 0 : 7);
}
