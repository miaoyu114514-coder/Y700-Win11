/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdint.h>
#define METER_GUID {0x401725ad,0xa1ce,0x4ec1,{0x8f,0x65,0x3f,0xd3,0x18,0x70,0x01,0x04}}
#define METER_DIAG CTL_CODE(FILE_DEVICE_UNKNOWN,0x849,METHOD_BUFFERED,FILE_READ_ACCESS)
#define METER_VERSION 1u
enum Phase {
    Off, Discover, NoTable, NoPartition, InvalidLayout, WaitAdsp, MutexBusy, NeedFifo,
    LinkBusy, Negotiating, ChannelWait, Reading, Fresh, InvalidSample, Stale, LinkLost
};
typedef struct {
    uint32_t version, phase, valid, soc100, voltageUv, status, online, tag;
    uint32_t samples, timeouts, invalid, ignored, ageMs, adspState, itemMask;
    uint32_t txTail, txHead, rxTail, rxHead, messagesIn, messagesOut, up, field;
    uint32_t replies, lastCode, rxBytes, txBytes, agreed, sent, published;
} MeterReport;
#define FRESH_MS 45000u
#define PERIOD_MS 10000u
#define CHARGING 1u
#define DISCHARGING 2u
#define IDLE 3u
#define FULL 4u
/* The class accepts relative capacity. Keep the firmware's 1/100 percent units throughout. */
static inline uint32_t powerFlags(const MeterReport *r) {
    uint32_t f=r->online?1u:0u;
    if(r->status==CHARGING) f|=4u;
    if(r->status==DISCHARGING) f|=2u;
    return f;
}
