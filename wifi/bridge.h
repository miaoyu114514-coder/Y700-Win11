/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "api.h"

#ifdef __cplusplus
extern "C" {
#endif

enum WifiRegionIdx {
    WIFI_REG_GCC = 0,
    WIFI_REG_PARF,
    WIFI_REG_PHY,
    WIFI_REG_SPMI,
    WIFI_REG_GPIO16,
    WIFI_REG_GPIO18,
    WIFI_REG_GPIO102,
    WIFI_REG_GPIO103,
    WIFI_REG_GPIO104,
    WIFI_REG_TCSR,
    WIFI_REG_SMMU,
    WIFI_REG_RSC,
    WIFI_REG_DBI_ATU,
    WIFI_REG_CFG,
    WIFI_REG_BAR0,
    WIFI_REG_COUNT
};

typedef struct WifiOsOps {
    void *ctx;
    uint32_t (*rd32)(void *ctx, unsigned reg_idx, uint32_t off);
    void     (*wr32)(void *ctx, unsigned reg_idx, uint32_t off, uint32_t val);
    void     (*delay_us)(void *ctx, unsigned us);
    void     (*sleep_ms)(void *ctx, unsigned ms);
    uint64_t (*now_ms)(void *ctx);
    void    *(*alloc_np)(void *ctx, size_t bytes);
    void     (*free_np)(void *ctx, void *ptr);
    volatile uint32_t *(*map_ro)(void *ctx, uint64_t phys, uint32_t len);
    void     (*unmap_ro)(void *ctx, volatile uint32_t *va, uint32_t len);
    uint32_t (*rd_ro32)(volatile uint32_t *va, uint32_t byte_off);
    int      (*map_bar0)(void *ctx, uint64_t phys, uint32_t len);
    void     (*unmap_bar0)(void *ctx);
    uint32_t (*bar0_rd32)(void *ctx, uint32_t off);
    void     (*bar0_wr32)(void *ctx, uint32_t off, uint32_t val);
    void    *(*alloc_dma)(void *ctx, uint32_t bytes, uint32_t align_bytes, uint64_t *phys_out, void **raw_out);
    void     (*free_dma)(void *ctx, void *raw_handle);
    void    *(*alloc_dma_blocks)(void *ctx, uint32_t num_2mb_blocks, uint64_t *block_pas_out, void **raw_out);
    void     (*free_dma_blocks)(void *ctx, void *raw_handle);
    uint32_t (*file_size)(void *ctx, const char *name);
    int      (*file_read)(void *ctx, const char *name, uint64_t offset, void *dst, uint32_t bytes);
    /* Stage 3 NDIS 6.30 data-path & entropy callbacks */
    void     (*net_rx)(void *ctx, const uint8_t *frame, uint32_t len);
    void     (*net_link)(void *ctx, int up, uint64_t link_bps);
    int      (*net_tx_pop)(void *ctx, uint8_t *dst, uint32_t cap, uint32_t *len_out);
    void     (*random_bytes)(void *ctx, uint8_t *dst, uint32_t len);
} WifiOsOps;

typedef struct WifiCore WifiCore;

WifiCore *wifi_core_create(const WifiOsOps *ops, const uint8_t station_mac[6]);
void      wifi_core_destroy(WifiCore *core);
void      wifi_core_ioctl(WifiCore *core, const Y7WifiRequest *req, Y7WifiResponse *resp);
void      wifi_core_shutdown(WifiCore *core);
/* Returns 1 if active traffic/state machine wants immediate next tick, 0 if idle */
int       wifi_core_tick(WifiCore *core);
int       wifi_core_is_running(WifiCore *core);

#ifdef __cplusplus
}
#endif
