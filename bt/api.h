/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>

#define Y700_BT_DEVICE_PATH L"\\\\.\\Y700BtDiag"
#define Y700_BT_ABI_VERSION 1u
#define IOCTL_Y700_BT_STATUS CTL_CODE(FILE_DEVICE_UNKNOWN, 0x820, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define Y7BT_LOG_CAP 16384u

typedef struct Y7BtStatus {
    uint32_t version;
    int32_t  boot_rc;
    int32_t  boot_step;
    uint32_t ready;
    uint32_t baud;
    uint32_t soc_ver;
    uint16_t rom_ver;
    uint16_t board_id;
    uint8_t  bd_addr[6];
    uint8_t  reserved[2];
    char     build_info[64];
    uint64_t tx_cmds;
    uint64_t tx_acls;
    uint64_t rx_events;
    uint64_t rx_acls;
    uint64_t tx_bytes;
    uint64_t rx_bytes;
    uint64_t rx_drops;
    uint32_t bthx_get_ver;
    uint32_t bthx_set_ver;
    uint32_t bthx_query_caps;
    uint32_t log_len;
    char     log[Y7BT_LOG_CAP];
} Y7BtStatus;
