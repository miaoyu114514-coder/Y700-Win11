/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "api.h"

#ifdef __cplusplus
extern "C" {
#endif

enum BtRegionIdx {
    BT_REG_GCC = 0,      /* 0x00100000 len 0x60000 */
    BT_REG_TLMM,         /* 0x0F100000 len 0x1D000 */
    BT_REG_SE6,          /* 0x00898000 len 0x04000 */
    BT_REG_QUP2,         /* 0x008C0000 len 0x02000 */
    BT_REG_SPMI,         /* 0x0C400000 len 0x50000 (core/cnfg/obsv) */
    BT_REG_RSC,          /* 0x16520000 len 0x10000 (RPMh DRV-2) */
    BT_REG_COUNT
};

typedef struct BtOsOps {
    void *ctx;
    uint32_t (*rd32)(void *ctx, unsigned reg_idx, uint32_t off);
    void     (*wr32)(void *ctx, unsigned reg_idx, uint32_t off, uint32_t val);
    void     (*delay_us)(void *ctx, unsigned us);
    void     (*sleep_ms)(void *ctx, unsigned ms);
    uint64_t (*now_us)(void *ctx);
    void    *(*alloc_np)(void *ctx, size_t bytes);
    void     (*free_np)(void *ctx, void *ptr);
    volatile uint32_t *(*map_io)(void *ctx, uint64_t phys, uint32_t len, int writable);
    void     (*unmap_io)(void *ctx, volatile uint32_t *va, uint32_t len);
    uint32_t (*rd_io32)(volatile uint32_t *va, uint32_t byte_off);
    void     (*wr_io32)(volatile uint32_t *va, uint32_t byte_off, uint32_t val);
    uint32_t (*file_size)(void *ctx, const char *name);
    int      (*file_read)(void *ctx, const char *name, uint32_t offset, void *dst, uint32_t bytes);
    void     (*on_rx_hci)(void *ctx, uint8_t pkt_type, const uint8_t *data, uint32_t len);
} BtOsOps;

typedef struct BtCore BtCore;

BtCore *bt_core_create(const BtOsOps *ops, const uint8_t bd_addr[6]);
void    bt_core_destroy(BtCore *core);
int     bt_core_start(BtCore *core);
void    bt_core_stop(BtCore *core);
int     bt_core_send_hci(BtCore *core, uint8_t pkt_type, const uint8_t *data, uint32_t len);
int     bt_core_poll_rx(BtCore *core);
void    bt_core_get_status(BtCore *core, Y7BtStatus *out);

#ifdef __cplusplus
}
#endif
