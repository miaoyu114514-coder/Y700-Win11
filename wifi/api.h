/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>

#define Y700_WIFI_DEVICE_PATH L"\\\\.\\Y700WifiNdis"
#define Y700_WIFI_ABI_VERSION 3u
#define IOCTL_Y700_WIFI_CMD   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x810, METHOD_BUFFERED, FILE_ANY_ACCESS)

enum {
    Y7WIFI_CMD_SURVEY = 1,
    Y7WIFI_CMD_UP     = 2,
    Y7WIFI_CMD_DOWN   = 3,
    Y7WIFI_CMD_STATUS = 4,
    Y7WIFI_CMD_BOOT   = 5,
    Y7WIFI_CMD_SCAN   = 6,
    Y7WIFI_CMD_JOIN   = 7,
    Y7WIFI_CMD_LEAVE  = 8,
};

#define Y7WIFI_LOG_CAP 30720u

typedef struct Y7WifiRequest {
    uint32_t version;
    uint32_t command;
    uint32_t arg0;      /* up: gen (default 2); join: phy (0=legacy, 1=HT, 2=VHT) */
    uint32_t arg1;      /* up: stopStep */
    uint32_t ssid_len;
    uint32_t pass_len;
    char     ssid[36];
    char     pass[68];
} Y7WifiRequest;

typedef struct Y7WifiResponse {
    uint32_t version;
    int32_t  rc;
    int32_t  step;
    uint32_t powered;
    uint32_t link_up;
    uint32_t fw_ready;
    uint32_t associated;
    uint32_t authorized;
    uint32_t scan_count;
    uint32_t endpoint_id;
    uint32_t link_status;
    uint32_t bar0_bytes;
    uint64_t bar0_addr;
    uint32_t mhi_reglen;
    uint32_t bhi_off;
    uint32_t bhie_off;
    uint32_t mhi_status;
    uint32_t bhi_execenv;
    uint32_t smmu_slot;
    uint32_t smmu_bank;
    uint32_t chip_id;
    uint32_t fw_version;
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint32_t rx_eapol;
    uint8_t  mac[6];
    uint8_t  bssid[6];
    uint32_t log_len;
    char     log[Y7WIFI_LOG_CAP];
} Y7WifiResponse;
