// Host-only classifier tests. No hardware access, no privileged instructions.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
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
#define InterlockedIncrement(x) (++*(x))
#define KeWaitForSingleObject(a,...) do{assert(!*(a)); ++*(a);}while(0)
#define KeReleaseMutex(a,...) do{assert(*(a)==1); --*(a);}while(0)
#define KeQueryInterruptTime() 1ULL
#define DbgPrint(...) ((void)0)
#define SleepMs(x) ((void)0)
#define LogFlightPre(...) ((void)0)
#define LogFlightPost(...) ((void)0)
#define __asm__   /* remove the unexecuted DSB from the host-only mock */
#define volatile(...) ((void)0)
static int scenario, count;
static char line[352];
static Y700_TREE_EXT ext;
static void WriteFlightLine(const char* buf,ULONG len){
    assert(!ext.SmcMutex && len<sizeof(line));
    memcpy(line,buf,len); line[len]=0;
}
static void DoSmc64(ULONGLONG r[8]){
    count++;
    if(scenario==1){r[0]=UINT64_MAX;r[1]=1;r[2]=0;return;}
    if(scenario==2){r[0]=1;return;}
    if(scenario==3 || scenario==4 || scenario==5){
        if(r[0]==SCM_WAITQ_GET_WQ_CTX){r[0]=0;r[1]=scenario==3?3:1;r[3]=0;return;}
        if(r[0]==SCM_WAITQ_RESUME && scenario==4){r[0]=UINT64_MAX;r[1]=1;r[2]=0;return;}
        r[0]=2;r[1]=1;r[2]=0;return;
    }
    if(scenario==6 || (scenario==7 && count==1)){r[0]=(ULONGLONG)-12;return;}
    if(scenario==8 && count==1){r[0]=1;return;}
    r[0]=r[1]=r[2]=r[3]=0;
}
#ifdef DIAG
#include "new.inc"
#else
#include "old.inc"
#endif
int main(){
    const char *names[]={"direct","direct","interrupt-limit","wait-timeout","resume","wait-round-limit","busy-limit","direct","direct"};
    for(scenario=0;scenario<9;scenario++){
        ULONGLONG args[10]={1}, result[4]={0};
        count=0;line[0]=0;
        LONGLONG rc=ExecuteSmcWithWaitq(&ext,0,0x02000205u,1,args,result);
        printf("%d:%d:%lld:%llx:%llx:%llx:%llx\n",scenario,count,(long long)rc,
            (unsigned long long)result[0],(unsigned long long)result[1],
            (unsigned long long)result[2],(unsigned long long)result[3]);
        assert(!ext.SmcMutex);
#ifdef DIAG
        assert(strstr(line,names[scenario]));
        if(scenario==3)assert(strstr(line,"raw=0000000000000002")&&strstr(line,"polls=000007D0"));
        if(scenario==2)assert(strstr(line,"raw=0000000000000001")&&strstr(line,"irq=000007D0"));
        if(scenario==1)assert(strstr(line,"raw=FFFFFFFFFFFFFFFF")&&strstr(line,"delivered=FFFFFFFFFFFFFFFF"));
        if(scenario==7)assert(strstr(line,"tries=0002"));
        fprintf(stderr,"%s",line);
#endif
    }
    ULONGLONG args[10]={13}, result[4]={0};
    line[0]=0;
    ExecuteSmcWithWaitq(&ext,0,0x02000205u,1,args,result);
    assert(!line[0]);
    return 0;
}
