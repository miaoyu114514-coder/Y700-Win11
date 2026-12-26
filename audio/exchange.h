/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>
#define ADSP_EXCHANGE CTL_CODE(FILE_DEVICE_UNKNOWN,0x863,METHOD_BUFFERED,FILE_ANY_ACCESS)
#define ADSP_REV 0x41373031u
#define ADSP_MAX 512u
#define ADSP_QUEUE 16u
typedef struct {uint32_t size;uint8_t data[ADSP_MAX];} DspMessage;
typedef struct {
    uint32_t version, up, sent, lost, pending, phase;
    DspMessage tx,rx;
} DspExchange;
