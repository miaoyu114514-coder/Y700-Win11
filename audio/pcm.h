/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include "board.h"
#define PCM_IO CTL_CODE(FILE_DEVICE_UNKNOWN,0x87a,METHOD_BUFFERED,FILE_ANY_ACCESS)
#define PCM_REV 0x50434d32u
enum {PcmAllocate=1,PcmTransfer,PcmRelease,PcmSurvey,PcmAbandon};
/* This private interface never accepts addresses, SIDs, register offsets or pointers. */
typedef struct {
    uint32_t rev,action,slot,bank,matches,fsr,lease,reuses;
    int16_t samples[SLOT_BYTES/2];
} PcmRequest;
#ifdef __cplusplus
extern "C" {
#endif
int pcmHandle(void **context,volatile void *mmu,PcmRequest *request);
void pcmHalt(void **context);
#ifdef __cplusplus
}
#endif
