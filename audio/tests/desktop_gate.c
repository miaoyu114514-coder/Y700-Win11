// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the real desktop policy using an in-memory registry.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>
typedef int WDFKEY,NTSTATUS;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef struct {
    ULONGLONG epoch;
    ULONG quarantined,verified,mapOK,routeOK,desktopActive,desktopClean;
} Device;
enum {TRUE=1,FALSE=0,KEY_QUERY_VALUE=1,KEY_SET_VALUE=2,REG_QWORD=11,
      STATUS_SUCCESS=0,STATUS_DEVICE_NOT_READY=-1,PASSIVE_LEVEL=0};
#define DECLARE_CONST_UNICODE_STRING(n,s) const wchar_t *n=s
#define NT_SUCCESS(s) ((s)>=0)
#define CHECK(x) do{int r_=(x);if(r_)return r_;}while(0)
#define WdfDriverOpenParametersRegistryKey(d,f,a,out) (*(out)=1,0)
#define WdfRegistryClose(k) ((void)(k))
#define KeGetCurrentIrql() 0
#define gateKey(c,out) (*(out)=2,0)
#define WdfRegistryWdmGetHandle(k) (k)
static ULONG busy,build,committed,clean;
static ULONGLONG approval;
static int conflict,failFlush;
static void record(const wchar_t *k,ULONG n){assert(!wcscmp(k,L"DesktopClean"));clean=n;}
static NTSTATUS desktopProviders(void){return conflict?-1:0;}
static NTSTATUS WdfRegistryQueryULong(int k,const wchar_t **name,ULONG *out){
    assert(k==1);*out=!wcscmp(*name,L"DesktopBusy")?busy:build;return 0;
}
static NTSTATUS WdfRegistryAssignULong(int k,const wchar_t **name,ULONG value){
    assert(k==1&&!wcscmp(*name,L"DesktopBusy"));busy=value;return 0;
}
static NTSTATUS ZwFlushKey(int k){assert(k==1&&busy);committed++;return failFlush?-1:0;}
static NTSTATUS WdfRegistryQueryValue(int k,const wchar_t **name,ULONG bytes,ULONGLONG *v,ULONG *size,ULONG *type){
    assert(k==2&&!wcscmp(*name,L"DesktopEpoch")&&bytes==8);
    *v=approval;*size=8;*type=REG_QWORD;return 0;
}
#include "desktop_under_test.inc"
int main(void){
    Device d={.epoch=88,.mapOK=1,.routeOK=1,.verified=2};
    assert(desktopBegin(&d)<0);
    approval=88;d.verified=1;assert(desktopBegin(&d)<0);
    d.verified=2;conflict=1;assert(desktopBegin(&d)<0&&!busy);
    conflict=0;assert(!desktopBegin(&d)&&busy&&committed==1);
    desktopEnd(&d,0);assert(!busy&&clean==1);
    Device boot={.epoch=89};
    assert(desktopBegin(&boot)<0);
    build=DESKTOP_BUILD;assert(!desktopBegin(&boot)&&busy);
    Device powerLoss={.epoch=90};
    assert(desktopBegin(&powerLoss)<0);
    desktopEnd(&boot,-1);assert(busy&&desktopBegin(&powerLoss)<0);
    busy=0;failFlush=1;assert(desktopBegin(&powerLoss)<0&&busy&&!powerLoss.desktopActive);
    busy=0;failFlush=0;
    for(unsigned i=0;i<1000;i++){
        assert(!desktopBegin(&powerLoss)&&busy);desktopEnd(&powerLoss,0);assert(!busy&&clean==i+1);
    }
    powerLoss.quarantined=1;assert(desktopBegin(&powerLoss)<0);
    puts("PASS desktop gate: stale approval, interrupted run, provider conflict, flush failure, quarantine and 1000 clean cycles");
}
