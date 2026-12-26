// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#define SPEAKER_IOVA 0x40000000u
#define SPEAKER_BYTES 65536u
#define PERIOD_FRAMES 480u
#define SLOT_BYTES (8u*PERIOD_FRAMES)
#define SLOT_COUNT 16u
typedef struct {
    uint32_t id[2], fmt[2], status[2], ctl[2], gain[2], error, bank, matches, fsr, pinCount, powered;
} BoardInfo;
#ifdef __cplusplus
extern "C" {
#endif
void *boardCreate(volatile void *gpio,volatile void *pins,BoardInfo *state);
int boardIdentify(void *board);
int boardOpen(void *board);
int boardPowerOn(void *board);
int boardPowerOff(void *board);
void boardClose(void *board);
void boardFree(void *board);

#ifdef __cplusplus
}
#endif
