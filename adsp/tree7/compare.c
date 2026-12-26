/* Host-only. Generated includes contain the real recording and loop bodies.
 * The primitive below returns synthetic values and never accesses hardware. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint64_t ULONGLONG;
typedef int64_t LONGLONG;
typedef int BOOLEAN;
typedef char CHAR;
typedef void VOID;
typedef struct { LONG FlightLogCount; int SmcMutex; ULONGLONG *ExtArgVa; struct {ULONGLONG QuadPart;} ExtArgPa; ULONG SmcOrder; } Y700_TREE_EXT;
#define TRUE 1
#define FALSE 0
#define SCM_X0_INTERRUPTED 1LL
#define SCM_X0_WAITQ_SLEEP 2LL
#define SCM_X0_EBUSY (-12LL)
#define SCM_WAITQ_RESUME 0x42002402ULL
#define SCM_WAITQ_GET_WQ_CTX 0xc2002403ULL
#define RtlZeroMemory(a,b) memset(a,0,b)
#define UNREFERENCED_PARAMETER(a) ((void)a)
#define InterlockedIncrement(x) (++*(x))
#define KeWaitForSingleObject(a,...) do {assert(!*(a)); ++*(a);}while(0)
#define KeReleaseMutex(a,...) do {assert(*(a)==1); --*(a);}while(0)
#define KeQueryInterruptTime() (++now)
#define DbgPrint(...) ((void)0)
#define SleepMs(x) record(0x30000000U + (x))
#define __asm__
#define volatile(...) ((void)0)
static Y700_TREE_EXT ext;
static ULONG scenario,count,polls,writes;
static ULONGLONG sequence, now;
static char buf[1260];
static void record(ULONGLONG v) {sequence = (sequence ^ v)*1099511628211ULL;}
static void WriteFlightLine(const char* data,ULONG len) {
    assert(!ext.SmcMutex && len < 896 && strlen(buf)+len < sizeof(buf));
    size_t n=strlen(buf);memcpy(buf+n,data,len);buf[n+len]=0;
    writes++;
}
static void DoSmc64(ULONGLONG r[8]){
    assert(ext.SmcMutex);
    for (int i=0;i<8;i++)record(r[i]);
    count++;
    if(scenario==1){r[0]=UINT64_MAX;r[1]=1;r[2]=0;return;}
    if(scenario==2){r[0]=1;r[1]=1;r[2]=0;return;}
    if(scenario==3 || scenario==4 || scenario==5 || (scenario>=9 && scenario<=13)){
        if(r[0]==SCM_WAITQ_GET_WQ_CTX){
            polls++;
            r[0]=scenario==11?UINT64_MAX:0;
            r[1]=scenario==3 || (scenario==9 && polls==1)?3:0x80000000u;
            r[2]=1;r[3]=scenario==9 && polls==1;
            if(scenario==10 && polls==1)r[0]=1;
            return;
        }
        if(r[0]==SCM_WAITQ_RESUME){
            if(scenario==4){r[0]=UINT64_MAX;r[1]=1;r[2]=0;return;}
            if(scenario==9||scenario==10){r[0]=0;r[1]=2;return;}
            if(scenario==12){r[0]=-12;r[1]=4;r[2]=8;return;}
            if(scenario==13){r[0]=1;return;}
        }
        if(scenario==10 && r[0]==1){r[0]=0;r[1]=0x80000000u;r[2]=1;r[3]=0;return;}
        if(scenario==13 && r[0]==1){r[0]=1;return;}
        r[0]=2;r[1]=0x80000000u;r[2]=1;return;
    }
    if(scenario==6||(scenario==7 && count==1)){r[0]=-12;r[1]=5;r[2]=6;return;}
    if(scenario==8 && count==1){r[0]=1;return;}
    r[0]=r[1]=r[2]=r[3]=0;
}
#ifdef DIAG
#include "new.inc"
#else
#include "old.inc"
#endif
static void run(ULONG id,ULONG target,ULONG n,ULONG tag,ULONG initial,int diag){
    ULONGLONG a[10]={target},o[4]={0};
    memset(&ext,0,sizeof(ext));ext.FlightLogCount=initial;
    count=polls=writes=0;sequence=now=0;buf[0]=0;
    LONGLONG rc=ExecuteSmcWithWaitq(&ext,tag,id,n,a,o);
    assert(!ext.SmcMutex && writes==(initial>=96?0:2));
    char *diagline=strstr(buf,"PAS1 #");
#ifdef DIAG
    if(diag){
        assert(diagline && strstr(diagline," total100ns="));
        fprintf(stderr,"%s",buf);
    }else assert(!diagline);
#else
    assert(!diagline);
#endif
    if(diagline)*diagline=0;
    printf("%u:%x:%x:%u:%lu:%lld:%llx:%llx:%llx:%llx:%llx:%s\n",scenario,id,target,count,
      (unsigned long)writes,(long long)rc,(unsigned long long)o[0],(unsigned long long)o[1],
      (unsigned long long)o[2],(unsigned long long)o[3],(unsigned long long)sequence,buf);
}
int main(void){
    const ULONG targets[]={1,18,36,37,13};
    for(scenario=0; scenario<14; ++scenario){
        for(int i=0;i<5;i++){
            run(0x02000201,targets[i],2,0,0,1);
            run(0x02000202,targets[i],3,0,0,1);
            run(0x02000205,targets[i],1,0,0,1);
        }
        run(0x02002801,11,1,0,0,1);
        run(0x02002001,0,0,0,0,1);
        run(0x02000205,255,1,0,0,0);
        run(0x02000205,1,1,1,0,0);
        run(0x02002801,11,1,0,96,0);
        run(0x02002801,12,1,0,0,0);
    }
    scenario=0;
    run(0x02002801,11,1,0,95,1);
    return 0;
}
