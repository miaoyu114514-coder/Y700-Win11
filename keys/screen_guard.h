// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
// Bit 0 is the real Windows display-off state. Bit 1 and up count transitions.
// The private backlight toggle does not change this state.
static inline uint32_t screenTransition(uint32_t old, uint32_t display) {
    if(display>2)return old;
    uint32_t off=display==0;
    return (old&1u)==off ? old : ((old+2u)&~1u)|off;
}
enum { ScreenSkip, ScreenSample, ScreenReset, ScreenResetAndSample };
static inline unsigned screenPoll(uint32_t *seen,uint32_t epoch) {
    unsigned action=(*seen!=epoch)?ScreenReset:ScreenSkip;
    *seen=epoch;
    return action+!(epoch&1u);
}
