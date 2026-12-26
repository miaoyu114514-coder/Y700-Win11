/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef Y700_SCMI_API_H
#define Y700_SCMI_API_H
#include <stdint.h>

#define Y700_SCMI_DEVICE_PATH  L"\\\\.\\Y700ScmiPerf"
#define IOCTL_Y700_SCMI_STATUS CTL_CODE(FILE_DEVICE_UNKNOWN, 0x840, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_Y700_SCMI_SET    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x841, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct {
    uint32_t domain;      /* 0=Perf(CPU0-5), 1=Prime(CPU6-7), 0xFFFFFFFF=both */
    uint32_t level_index; /* 0..count-1, or 0xFFFFFFFF=max, 0xFFFFFFFE=balanced */
} Y7ScmiSetReq;

typedef struct {
    char     name[20];
    uint32_t count;
    uint32_t cur_index;
    uint32_t cur_khz;
    uint32_t min_limit_idx;
    uint32_t max_limit_idx;
    uint32_t sustained_khz;
    uint32_t levels_khz[32];
} Y7ScmiDomainInfo;

typedef struct {
    uint32_t ready;
    uint32_t base_ver;
    uint32_t perf_ver;
    uint32_t num_domains;
    int32_t  probe_err;
    int32_t  boot_rc[2];
    uint32_t boot_before_khz[2];
    uint32_t boot_after_khz[2];
    Y7ScmiDomainInfo dom[2];
} Y7ScmiStatus;

#endif
