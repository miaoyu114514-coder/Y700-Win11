/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>
#include "../../drivers_prep/novatek_nt36536_hw.h"
#define Y_MAX 10
#define Y_FRAME 65
#define Y_VERSION 1
#define Y_TOUCH_GUID {0x401725ad,0xa1ce,0x4ec1,{0x8f,0x65,0x3f,0xd3,0x18,0x70,0x01,0x01}}
#define Y_LIGHT_GUID {0x401725ad,0xa1ce,0x4ec1,{0x8f,0x65,0x3f,0xd3,0x18,0x70,0x01,0x02}}
#define Y_CONTROL CTL_CODE(FILE_DEVICE_UNKNOWN,0x807,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
enum Command { Y_STATUS, Y_PROBE, Y_START, Y_STOP, Y_LEVEL, Y_FLIP };
enum Result { Y_OK, Y_BUSY, Y_OWNED, Y_MUX, Y_ID, Y_CASCADE, Y_COPY, Y_BOOT, Y_INFO,
              Y_RECOVERY, Y_BAD_FRAMES, Y_HID, Y_I2C, Y_RANGE, Y_ROLLBACK, Y_UNCERTAIN,
              Y_NOT_RUNNING, Y_CANCELLED, Y_DARK };
typedef struct { uint32_t version, command, value; } Request;
typedef struct {
    uint32_t version, result, running, flip, level, previous, good, bad, contacts, reports, hidError;
    uint32_t ctl[5], levels, elapsedMs, bytesSent;
    uint8_t id[6], boot, firmware, wide, cascade, irq, reserved;
    uint16_t lastX, lastY;
} Diagnostics;
