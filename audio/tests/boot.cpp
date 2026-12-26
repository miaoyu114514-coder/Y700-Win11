// SPDX-License-Identifier: BSD-2-Clause-Patent
// Simulate the KMDF registry calls used by the actual driver preparation code.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <cstring>
#include "permit.h"
using NTSTATUS=int;
using ULONG=uint32_t;
using ULONGLONG=uint64_t;
using WDFKEY=int;
using BOOLEAN=bool;
struct Device {ULONGLONG epoch;bool quarantined; ULONGLONG lastGrant; unsigned verified;};
struct LARGE_INTEGER {int64_t QuadPart;};
#define DECLARE_CONST_UNICODE_STRING(n,s) const wchar_t *n=s
#define NT_SUCCESS(s) ((s)>=0)
#define WDF_NO_OBJECT_ATTRIBUTES nullptr
#define TRUE true
#define FALSE false
enum {KEY_CREATE_SUB_KEY=4,KEY_QUERY_VALUE=1,KEY_SET_VALUE=2,REG_OPTION_VOLATILE=1,REG_BINARY=3,REG_QWORD=11};
static PlaybackPermit grant;
static ULONGLONG published,now;
static int inject;
static ULONG length=24,type=REG_BINARY;
static int WdfGetDriver(){return 1;}
static int WdfDriverOpenParametersRegistryKey(int,int,void*,WDFKEY *out){*out=1;return inject==1?-1:0;}
static int WdfRegistryCreateKey(int k,const wchar_t **n,int,unsigned options,void*,void*,WDFKEY *out){
    assert(k==1&&!wcscmp(*n,L"SessionV2")&&options==REG_OPTION_VOLATILE);
    *out=2;return inject==2?-1:0;
}
static int WdfRegistryOpenKey(int k,const wchar_t **n,int,void*,WDFKEY *out){
    assert(k==1&&!wcscmp(*n,L"SessionV2"));*out=2;return inject==5?-1:0;
}
static void WdfRegistryClose(int){}
static int WdfRegistryAssignValue(int k,const wchar_t **n,int t,unsigned size,void *v){
    assert(k==2);
    if(!wcscmp(*n,L"Permit")){
        assert(t==REG_BINARY&&size==24);if(inject==3)return -1;
        memcpy(&grant,v,24);
    }else{
        assert(!wcscmp(*n,L"Epoch")&&t==REG_QWORD&&size==8);if(inject==4)return -1;
        memcpy(&published,v,8);
    }
    return 0;
}
static int WdfRegistryQueryValue(int k,const wchar_t **n,unsigned size,void *v,ULONG *len,ULONG *kind){
    assert(k==2&&!wcscmp(*n,L"Permit")&&size==24);
    if(inject==6)return -1;
    memcpy(v,&grant,24);*len=length;*kind=type;return 0;
}
static void KeQuerySystemTimePrecise(LARGE_INTEGER *t){static int64_t stamp=100;t->QuadPart=stamp+=100;}
static LARGE_INTEGER KeQueryPerformanceCounter(void*){return {303};}
static ULONGLONG KeQueryInterruptTime(){return now*10000;}
#include "gate_under_test.inc"
int main(){
    Device d={};now=100;
    assert(!resetGate(&d)&&published&&published==d.epoch&&!playbackMode(&d));
    for(unsigned mode=1;mode<=3;mode++){
        grant={published,now+14000,mode};
#ifdef AUX_NATIVE
        d.lastGrant=0;
        assert(playbackMode(&d)==(mode==ModeListen?0:mode));
        assert(playbackMode(&d)==0);
#else
        assert(playbackMode(&d)==mode);
#endif
        // No finally handler; simulate an unclean boot with stale registry data.
        PlaybackPermit saved=grant;now=0;
        assert(!resetGate(&d)&&published!=saved.epoch&&!grant.mode&&!playbackMode(&d));
        grant=saved;assert(!playbackMode(&d));
    }
#ifdef AUX_NATIVE
    for(unsigned side=6;side<=7;side++){
        grant={published,now+12000+side,side};d.lastGrant=0;
        d.verified=1;assert(!playbackMode(&d));
        d.verified=2;assert(playbackMode(&d)==side && !playbackMode(&d));
        grant.untilMs=now+16000;assert(!playbackMode(&d));
        grant.epoch--;grant.untilMs=now+13000;assert(!playbackMode(&d));
    }
#endif
    for(inject=1;inject<=4;inject++){
        grant={published,now+14000,ModeCheck};
        assert(resetGate(&d)<0&&!d.epoch&&!playbackMode(&d));
    }
    inject=0;assert(!resetGate(&d));
    grant={published,now+14000,ModeListen};
    for(inject=5;inject<=6;inject++)assert(!playbackMode(&d));
    inject=0;length=8;assert(!playbackMode(&d));
    length=24;type=REG_QWORD;assert(!playbackMode(&d));
    type=REG_BINARY;d.quarantined=true;assert(!playbackMode(&d));
    puts("PASS actual resetGate + playbackMode under KMDF mocks: 3 interrupted modes, stale replay, 6 API failures, malformed permit and quarantine");
}
