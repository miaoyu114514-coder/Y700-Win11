/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static HANDLE gLog = INVALID_HANDLE_VALUE;

static void log_str(const char *s) {
    if (!s || gLog == INVALID_HANDLE_VALUE) return;
    DWORD n = 0;
    while (s[n]) ++n;
    DWORD written = 0;
    WriteFile(gLog, s, n, &written, NULL);
}

static void log_fmt(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(buf, fmt, ap);
    va_end(ap);
    log_str(buf);
}

static void dump_paths(const char *label, UINT32 flags) {
    UINT32 np = 0, nm = 0;
    LONG rc = GetDisplayConfigBufferSizes(flags, &np, &nm);
    log_fmt("[%s] GetSizes rc=%ld np=%u nm=%u\r\n", label, rc, np, nm);
    if (rc != ERROR_SUCCESS || np == 0) return;

    HANDLE heap = GetProcessHeap();
    DISPLAYCONFIG_PATH_INFO *paths = (DISPLAYCONFIG_PATH_INFO *)HeapAlloc(heap, HEAP_ZERO_MEMORY, np * sizeof(*paths));
    DISPLAYCONFIG_MODE_INFO *modes = (DISPLAYCONFIG_MODE_INFO *)HeapAlloc(heap, HEAP_ZERO_MEMORY, (nm ? nm : 1) * sizeof(*modes));
    if (!paths || !modes) {
        if (paths) HeapFree(heap, 0, paths);
        if (modes) HeapFree(heap, 0, modes);
        return;
    }

    rc = QueryDisplayConfig(flags, &np, paths, &nm, modes, NULL);
    log_fmt("[%s] Query rc=%ld np=%u nm=%u\r\n", label, rc, np, nm);
    if (rc == ERROR_SUCCESS) {
        for (UINT32 i = 0; i < np; ++i) {
            const DISPLAYCONFIG_PATH_INFO *p = &paths[i];
            UINT32 w = 0, h = 0;
            if (p->sourceInfo.modeInfoIdx < nm &&
                modes[p->sourceInfo.modeInfoIdx].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
                w = modes[p->sourceInfo.modeInfoIdx].sourceMode.width;
                h = modes[p->sourceInfo.modeInfoIdx].sourceMode.height;
            }
            log_fmt("  path[%u]: flags=0x%X adp=0x%08lX src=%u tgt=%u tech=0x%08X rot=%u scale=%u avail=%d res=%ux%u\r\n",
                    i, p->flags, (unsigned long)p->targetInfo.adapterId.LowPart,
                    p->sourceInfo.id, p->targetInfo.id,
                    (unsigned)p->targetInfo.outputTechnology,
                    (unsigned)p->targetInfo.rotation,
                    (unsigned)p->targetInfo.scaling,
                    (int)p->targetInfo.targetAvailable,
                    w, h);
        }
    }
    HeapFree(heap, 0, paths);
    HeapFree(heap, 0, modes);
}

static LONG apply_internal_only(UINT32 desiredRot) {
    UINT32 np = 0, nm = 0;
    LONG rc = GetDisplayConfigBufferSizes(QDC_ALL_PATHS, &np, &nm);
    if (rc != ERROR_SUCCESS || np == 0) return rc ? rc : ERROR_NOT_FOUND;

    HANDLE heap = GetProcessHeap();
    DISPLAYCONFIG_PATH_INFO *paths = (DISPLAYCONFIG_PATH_INFO *)HeapAlloc(heap, HEAP_ZERO_MEMORY, np * sizeof(*paths));
    DISPLAYCONFIG_MODE_INFO *modes = (DISPLAYCONFIG_MODE_INFO *)HeapAlloc(heap, HEAP_ZERO_MEMORY, (nm ? nm : 1) * sizeof(*modes));
    if (!paths || !modes) {
        if (paths) HeapFree(heap, 0, paths);
        if (modes) HeapFree(heap, 0, modes);
        return ERROR_OUTOFMEMORY;
    }

    rc = QueryDisplayConfig(QDC_ALL_PATHS, &np, paths, &nm, modes, NULL);
    if (rc != ERROR_SUCCESS) {
        HeapFree(heap, 0, paths);
        HeapFree(heap, 0, modes);
        return rc;
    }

    int foundInternal = -1;
    for (UINT32 i = 0; i < np; ++i) {
        if (paths[i].targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL &&
            paths[i].targetInfo.targetAvailable) {
            foundInternal = (int)i;
            break;
        }
    }

    if (foundInternal < 0) {
        HeapFree(heap, 0, paths);
        HeapFree(heap, 0, modes);
        return ERROR_NOT_FOUND;
    }

    /* Try Windows native INTERNAL-only topology first */
    rc = SetDisplayConfig(0, NULL, 0, NULL, SDC_TOPOLOGY_INTERNAL | SDC_APPLY);
    log_fmt("SetDisplayConfig(SDC_TOPOLOGY_INTERNAL) rc=%ld\r\n", rc);

    if (rc != ERROR_SUCCESS) {
        DISPLAYCONFIG_PATH_INFO singlePath = paths[foundInternal];
        singlePath.flags = DISPLAYCONFIG_PATH_ACTIVE;
        singlePath.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        singlePath.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        singlePath.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;
        if (desiredRot >= 1 && desiredRot <= 4) {
            singlePath.targetInfo.rotation = (DISPLAYCONFIG_ROTATION)desiredRot;
        }
        rc = SetDisplayConfig(1, &singlePath, 0, NULL,
                              SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE);
        log_fmt("SetDisplayConfig(SINGLE_PATH) rc=%ld\r\n", rc);
    }

    if (rc == ERROR_SUCCESS && desiredRot >= 1 && desiredRot <= 4) {
        Sleep(300);
        UINT32 ap = 0, am = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &ap, &am) == ERROR_SUCCESS && ap == 1) {
            DISPLAYCONFIG_PATH_INFO *apaths = (DISPLAYCONFIG_PATH_INFO *)HeapAlloc(heap, HEAP_ZERO_MEMORY, ap * sizeof(*apaths));
            DISPLAYCONFIG_MODE_INFO *amodes = (DISPLAYCONFIG_MODE_INFO *)HeapAlloc(heap, HEAP_ZERO_MEMORY, (am ? am : 1) * sizeof(*amodes));
            if (apaths && amodes &&
                QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &ap, apaths, &am, amodes, NULL) == ERROR_SUCCESS) {
                if (apaths[0].targetInfo.rotation != (DISPLAYCONFIG_ROTATION)desiredRot) {
                    DISPLAYCONFIG_PATH_INFO p = apaths[0];
                    p.flags = DISPLAYCONFIG_PATH_ACTIVE;
                    p.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
                    p.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
                    p.targetInfo.rotation = (DISPLAYCONFIG_ROTATION)desiredRot;
                    p.targetInfo.scaling = DISPLAYCONFIG_SCALING_IDENTITY;
                    LONG rcRot = SetDisplayConfig(1, &p, 0, NULL,
                                                  SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE);
                    log_fmt("SetDisplayConfig(ROT=%u) rc=%ld\r\n", desiredRot, rcRot);
                }
            }
            if (apaths) HeapFree(heap, 0, apaths);
            if (amodes) HeapFree(heap, 0, amodes);
        }
    }

    HeapFree(heap, 0, paths);
    HeapFree(heap, 0, modes);
    return rc;
}

static int has_substr(const char *s, const char *sub) {
    if (!s || !sub) return 0;
    for (; *s; ++s) {
        const char *a = s, *b = sub;
        while (*a && *b && *a == *b) { ++a; ++b; }
        if (!*b) return 1;
    }
    return 0;
}

void mainCRTStartup(void) {
    const char *cmd = GetCommandLineA();
    gLog = CreateFileA("C:\\Y700Display\\dispcfg.log", GENERIC_WRITE, FILE_SHARE_READ,
                       NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

    if (has_substr(cmd, "internal")) {
        UINT32 rot = 0;
        if (has_substr(cmd, "rot1")) rot = 1;
        else if (has_substr(cmd, "rot2")) rot = 2;
        else if (has_substr(cmd, "rot3")) rot = 3;
        else if (has_substr(cmd, "rot4")) rot = 4;
        dump_paths("BEFORE_ACTIVE", QDC_ONLY_ACTIVE_PATHS);
        LONG rc = apply_internal_only(rot);
        log_fmt("apply_internal_only(rot=%u) rc=%ld\r\n", rot, rc);
        Sleep(300);
        dump_paths("AFTER_ACTIVE", QDC_ONLY_ACTIVE_PATHS);
    } else if (has_substr(cmd, "external")) {
        LONG rc = SetDisplayConfig(0, NULL, 0, NULL, SDC_TOPOLOGY_EXTERNAL | SDC_APPLY);
        log_fmt("SetDisplayConfig(EXTERNAL) rc=%ld\r\n", rc);
        Sleep(300);
        dump_paths("AFTER_ACTIVE", QDC_ONLY_ACTIVE_PATHS);
    } else {
        dump_paths("ACTIVE", QDC_ONLY_ACTIVE_PATHS);
        dump_paths("ALL", QDC_ALL_PATHS);
    }

    if (gLog != INVALID_HANDLE_VALUE) CloseHandle(gLog);
    ExitProcess(0);
}
