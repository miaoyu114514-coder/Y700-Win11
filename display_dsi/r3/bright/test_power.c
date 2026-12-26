/* Portable tests of the driver logic and real lamp transaction with an in-memory bus. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../../../drivers/backlight/lamp.h"
#include "../../../keys/bright/switch.h"
typedef uint64_t ULONGLONG;
typedef uint16_t UINT16;
typedef unsigned long ULONG;
typedef unsigned char BOOLEAN,UCHAR;
typedef void VOID;
#define TRUE 1
#define FALSE 0
typedef struct {
    SwitchState blank; Diagnostics Diag;
    unsigned Active,SeenOn,SystemBlank,DisplayOn,HasSynced,CurrentPct,LastHw;
    unsigned Generation,OffAttempts,RestoreTries,OffEvents,OnEvents;
    int RetryLeft;
    ULONGLONG RestoreDue;
} AUX_BRIGHT_CTX;
typedef AUX_BRIGHT_CTX* WDFTIMER;
typedef AUX_BRIGHT_CTX* WDFDEVICE;
static AUX_BRIGHT_CTX c;
static int locked,queued,broken,failat,writes,change,wmifail;
static UCHAR pct,regs[256];
static ULONGLONG ms;
static const UINT16 kPctToHw[101]={[56]=1152,[65]=1595};
#define WdfWaitLockAcquire(l,y) do{assert(!locked);locked=1;}while(0)
#define WdfWaitLockRelease(l) do{assert(locked);locked=0;}while(0)
#define WdfWorkItemEnqueue(a) (++queued)
#define AuxBrightGetCtx(a) (a)
#define WdfTimerGetParentObject(a) (a)
#define WdfTimerStart(a,b) do{assert((b)>0);}while(0)
#define WDF_REL_TIMEOUT_IN_MS(x) (x)
#define InterlockedDecrement(x) (--*(x))
static ULONGLONG KeQueryInterruptTime(void){return ms*10000;}
static int rd(void *x,uint8_t a,uint8_t *v){(void)x;*v=regs[a];return !broken;}
static int wr(void *x,uint8_t a,uint8_t v){
    (void)x;assert(a==4||a==5);if(++writes==failat)return 0;regs[a]=v;return 1;
}
static unsigned OperateHwLocked(AUX_BRIGHT_CTX *ctx,int op,unsigned value){
    assert(locked && ctx->Active);
    Lamp l={NULL,rd,wr};
    if(op==2||op==3)return switchLamp(&l,&ctx->Diag,&ctx->blank,op==2);
    return apply_level(&l,&ctx->Diag,op,value);
}
static BOOLEAN QueryInternalMonitorPercent(UCHAR *x);
#include "power.inc"
static void display(unsigned a){assert(!locked);locked=1;DisplayLocked(&c,a);locked=0;}
static BOOLEAN QueryInternalMonitorPercent(UCHAR *x){
    assert(!locked);*x=pct;
    if(change){display(0);if(change==2)display(1);change=0;}
    return !wmifail;
}
static void syncNow(void){SyncHardwareNow(&c);assert(!locked);}
static void enter(void){locked=1;EnterLocked(&c);locked=0;}
static void leave(int final){locked=1;ExitLocked(&c,final);locked=0;}
static int level(void){assert((regs[4]&0xf0)==0xb0);return (regs[4]&15)*256+regs[5];}
static void tick(int t){ms+=t;RestoreTimeout(&c);assert(!locked);}
static void reset(int v){
    memset(&c,0,sizeof(c));memset(regs,0,sizeof(regs));
    ms=500;locked=broken=queued=writes=change=failat=wmifail=0;
    regs[Y700_BL_REG_CHIP_ID]=7;regs[4]=0xb0|(v>>8);regs[5]=(uint8_t)v;
    pct=56;c.CurrentPct=56;enter();display(1);
}
int main(void){
    for(int n=10;n<=4095;n++){
        reset(n);display(0);syncNow();assert(!level()&&c.SystemBlank&&c.blank.saved==(unsigned)n);
        display(0);syncNow();tick(9999);assert(writes==2&&!level());
        display(1);syncNow();tick(299);assert(!level());display(2);tick(15);
        assert(level()==n&&!c.blank.blank&&!c.SystemBlank&&queued==1);
    }
    reset(1152);display(0);syncNow();leave(0);tick(10000);assert(!level());
    enter();display(0);syncNow();tick(500);assert(!level());display(1);
    wmifail=1;tick(310);syncNow();assert(level()==1152);
    reset(1152);display(0);syncNow();leave(1);assert(level()==1152);
    reset(1152);display(0);syncNow();display(1);tick(150);display(0);tick(1000);assert(!level());
    display(1);pct=65;syncNow();assert(!level());tick(311);syncNow();assert(level()==1595);
    reset(1152);display(0);display(1);syncNow();assert(!c.SystemBlank&&level()==1152);
    reset(1152);pct=65;change=2;syncNow();assert(writes==0&&level()==1152);syncNow();assert(level()==1595);
    reset(1152);pct=65;change=1;syncNow();assert(writes==0);syncNow();assert(!level());
    reset(1152);display(2);syncNow();assert(level()==1152&&!writes);
    reset(1152);locked=1;assert(OperateHwLocked(&c,2,0)==Y_OK);ArmRestoreLocked(&c,8000);locked=0;
    display(0);tick(8050);assert(!level()&&c.SystemBlank);display(1);tick(311);assert(level()==1152);
    reset(1152);locked=1;assert(OperateHwLocked(&c,2,0)==Y_OK);locked=0;
    display(1);syncNow();assert(!level());pct=65;syncNow();assert(level()==1595);
    reset(0);display(0);syncNow();display(1);syncNow();tick(500);assert(!writes&&!level());
    reset(1152);broken=1;display(0);for(int j=0;j<15;j++)syncNow();assert(c.OffAttempts==3&&!writes);
    reset(1152);failat=2;display(0);syncNow();assert(level()==1152);syncNow();assert(!level());
    display(1);broken=1;tick(350);assert(c.blank.blank);broken=0;tick(350);assert(level()==1152);
    reset(1152);c.SeenOn=0;display(0);syncNow();assert(!writes);
    reset(1152);display(0);syncNow();display(1);leave(0);enter();tick(310);assert(level()==1152);
    puts("PASS 4086 nonzero brightness levels, duplicate events, dim, D0, shutdown, key, WMI races, I2C failures, cold startup, unknown zero");
}
