// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <cassert>
#include <cstdlib>
#include <cstdint>
#include <cstring>
using ULONG=uint32_t;
struct PHYSICAL_ADDRESS {int64_t QuadPart;};
constexpr unsigned PAGE_SIZE=4096, MmNonCached=0, POOL_FLAG_NON_PAGED=1;
static uint32_t regs[1<<18];
static uint64_t reads,writes,clock100;
static unsigned dropAt,allocs,frees;
static bool lowPower;
static uint8_t *pages;
static uint32_t READ_REGISTER_ULONG(volatile ULONG *p){
    assert(!lowPower && p>=regs && p<regs+(1<<18));
    ++reads;
    return *p;
}
static void WRITE_REGISTER_ULONG(volatile ULONG *p,unsigned v){
    assert(!lowPower && p>=regs && p<regs+(1<<18));
    assert(v!=0x0300006e);
    if(++writes!=dropAt)*p=v;
}
static uint64_t KeQueryInterruptTime(){return clock100+=10000;}
static void KeStallExecutionProcessor(unsigned){}
static void KeMemoryBarrier(){__sync_synchronize();}
static void *ExAllocatePool2(unsigned,size_t len,unsigned){return calloc(1,len);}
static void ExFreePool(void *p){free(p);}
static PHYSICAL_ADDRESS MmGetPhysicalAddress(void *){return {0x12345000};}
static void *MmAllocateContiguousMemorySpecifyCache(size_t bytes,PHYSICAL_ADDRESS,PHYSICAL_ADDRESS,PHYSICAL_ADDRESS,unsigned){
    assert(!pages && bytes==76*1024);++allocs;
    pages=(uint8_t*)aligned_alloc(PAGE_SIZE,bytes);
    assert(pages);memset(pages,0x35,bytes);return pages;
}
static void MmFreeContiguousMemorySpecifyCache(void *p,size_t,unsigned){
    assert(p&&p==pages);free(p);pages=nullptr;++frees;
}
