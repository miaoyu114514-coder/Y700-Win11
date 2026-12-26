/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <windef.h>
#include <mmsystem.h>
#include <ks.h>
#include <ksmedia.h>
#include <acx.h>
#include "exchange.h"
#include "pcm.h"
#include "../battery/meter.h"
#include "vendor/AudioSequence.h"
#include "vendor/Sm8750Gpr.h"
#define CHECK(x) do{NTSTATUS _ret=(x);if(!NT_SUCCESS(_ret))return _ret;}while(0)
#define TAG_AUDIO 'r7AY'
#define DEPTH 4u
#define PACKET_BYTES (PERIOD_FRAMES*4u)
static const GUID meterId=METER_GUID;
static const GUID componentId={0xeaf82646,0x6a88,0x4fda,{0x89,0x94,0x4c,0x75,0xf3,0x8d,0x42,0x50}};
