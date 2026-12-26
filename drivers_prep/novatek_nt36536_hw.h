// SPDX-License-Identifier: BSD-2-Clause-Patent
// Verified Hardware Constants for Lenovo Legion Y700 Gen 4 (TB322FU / elden / SM8750)
// Extracted from live.dts, mainline Linux gcc-sm8750.c, and hardware-verified macOS bring-up.
#pragma once
#include <stdint.h>

// ============================================================================
// 1. Touchscreen: Novatek NT36536 (CSOT 3K TDDI, 1904x3040 portrait, 10-pt + pen)
// ============================================================================
#define Y700_TOUCH_SPI_BASE          0x00A90000ULL  // QUPv3_1 SE4 GENI SPI (spi@a90000)
#define Y700_TOUCH_SPI_SIZE          0x00004000ULL
#define Y700_TOUCH_SPI_GIC_SPI       (0x165U + 32U) // GIC INTID 389 (level high)
#define Y700_TOUCH_SPI_MAX_HZ        10000000U      // 10 MHz (0x989680)

#define Y700_QUPV3_1_WRAP_BASE       0x00AC0000ULL  // qcom,qupv3_1_geni_se@ac0000
#define Y700_QUPV3_1_WRAP_SIZE       0x00002000ULL

// GCC Clock Registers (base 0x00100000, verified against mainline drivers/clk/qcom/gcc-sm8750.c)
#define Y700_GCC_BASE                0x00100000ULL
#define Y700_GCC_APCS_VOTE_2         0x00052008U    // enable_reg for QUPv3_1 clocks
#define Y700_GCC_QUP1_CORE_2X_BIT    (1U << 18)     // halt 0x2315c
#define Y700_GCC_QUP1_CORE_BIT       (1U << 19)     // halt 0x23148
#define Y700_GCC_QUP1_M_AHB_BIT      (1U << 20)     // halt 0x23140
#define Y700_GCC_QUP1_S_AHB_BIT      (1U << 21)     // halt 0x23144
#define Y700_GCC_QUP1_S4_CLK_BIT     (1U << 26)     // halt 0x183cc
#define Y700_GCC_QUP1_S4_CMD_RCGR    0x000183DCU    // gcc_qupv3_wrap1_s4_clk_src

// TLMM GPIOs (base 0x0F100000, stride 0x1000 per GPIO)
#define Y700_TLMM_BASE               0x0F100000ULL
#define Y700_TLMM_GIC_SPI            (0xD0U + 32U)  // TLMM summary IRQ: GIC INTID 240
#define Y700_GPIO_SPI4_MISO          48U            // qup1_se4_l0
#define Y700_GPIO_SPI4_MOSI          49U            // qup1_se4_l1
#define Y700_GPIO_SPI4_SCLK          50U            // qup1_se4_l2
#define Y700_GPIO_SPI4_CS            51U            // qup1_se4_l3
#define Y700_GPIO_TOUCH_IRQ          162U           // 0xA2 (0x0F1A2000), active-low/edge
#define Y700_GPIO_PANEL_RESET        98U            // 0x62 (0x0F162000), already HIGH from GOP

// NT36536 Firmware Geometry (novatek_ts_csot_3k_fw.bin, 253952 bytes)
#define Y700_TOUCH_FW_RAW_SIZE       253952U
#define Y700_TOUCH_ILM_SIZE          0x1FC2CU
#define Y700_TOUCH_DLM_SIZE          0x158C0U
#define Y700_TOUCH_HDR0_ADDR         0x1158C0U
#define Y700_TOUCH_WIDTH_PX          1904U          // Portrait native X (0..1903)
#define Y700_TOUCH_HEIGHT_PX         3040U          // Portrait native Y (0..3039)
#define Y700_TOUCH_PHYS_W_01MM       1180U          // 118.0 mm
#define Y700_TOUCH_PHYS_H_01MM       1900U          // 190.0 mm

// ============================================================================
// 2. Display Backlight: AW99706A over I2C (TLMM GPIO 8 SDA, GPIO 9 SCL)
// ============================================================================
#define Y700_GPIO_BL_SDA             8U             // 0x0F108000
#define Y700_GPIO_BL_SCL             9U             // 0x0F109000
#define Y700_BL_I2C_ADDR             0x76U
#define Y700_BL_REG_CHIP_ID          0x11U          // expected 0x07
#define Y700_BL_REG_BRT_HI           0x04U          // bits [3:0] -> [11:8]
#define Y700_BL_REG_BRT_LO           0x05U          // bits [7:0] -> [7:0]
#define Y700_BL_MAX_LEVEL            4095U

// ============================================================================
// 3. MicroSD Reader: SDCC2 / SDHCI-MSM v5 (potential inbox sdbus.sys PNP0D40)
// ============================================================================
#define Y700_SDCC2_BASE              0x08804000ULL
#define Y700_SDCC2_SIZE              0x00001000ULL
#define Y700_GCC_SDCC2_BASE          0x00114000ULL
#define Y700_TLMM_SDCC2_PULL_CTL     0x0F1DB000ULL  // active 0x00001E92
#define Y700_GPIO_SDCC2_CD           55U            // 0x0F137000

// ============================================================================
// 4. Wi-Fi 7 / BT: Qualcomm WCN7851 (peach / FastConnect 7900) on PCIe0
// ============================================================================
#define Y700_PCIE0_PARF_BASE         0x01C00000ULL
#define Y700_PCIE0_PHY_BASE          0x01C06000ULL
#define Y700_PCIE0_ECAM_BASE         0x40000000ULL
#define Y700_PCIE0_MMIO_BASE         0x40300000ULL
#define Y700_PCIE0_MMIO_SIZE         0x03D00000ULL
#define Y700_GPIO_WLAN_EN            16U
#define Y700_GPIO_PCIE0_PERST        102U           // 0x66
#define Y700_GPIO_PCIE0_WAKE         104U           // 0x68
