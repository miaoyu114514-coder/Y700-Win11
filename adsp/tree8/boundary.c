/* Offline test only. The header provides a host shim without privileged instructions. */
#include "shim.h"
enum PathType { DIRECT, RESUMING, POLLING };
static enum PathType path;
static ULONG requested, attempts, sent, pollStarts;
static ULONGLONG cookie;

static void DoSmc64(ULONGLONG r[8]){
    assert(ext.SmcMutex);
    count++;
    if (r[0]==SCM_WAITQ_GET_WQ_CTX) {
        pollStarts++;
        if(path!=POLLING || pollStarts>1){
            r[0]=0;r[1]=0x80000000u;r[2]=1;r[3]=0;
            return;
        }
    } else if(r[0]==SCM_WAITQ_RESUME){
        assert(r[1]==1 && r[2]==7);
        if(path==POLLING){r[0]=0;r[1]=r[2]=r[3]=0;return;}
    } else if(r[0]!=1 && path!=DIRECT){
        r[0]=2;r[1]=0x80000000u;r[2]=7;return;
    }
    if(attempts>0){
        assert(r[0]==1 && r[6]==cookie);
    }
    attempts++;
    if(sent<requested){
        r[0]=1;
        r[6]=cookie=++sent;
        return;
    }
    r[0]=0;r[1]=path==POLLING?0x80000000u:0;
    r[2]=path==POLLING?1:0;r[3]=0;
}

#ifdef REF
#include "v7.inc"
#define CAP 2000
#else
#include "new.inc"
#define CAP 10000
#endif

int main(void){
    const ULONG steps[]={0,76,1756,1999,2000,2001,9998,9999,10000,10001};
    for(int mode=0;mode<3;mode++)for(unsigned i=0;i<sizeof(steps)/sizeof(steps[0]);i++){
        requested=steps[i]; path=(enum PathType)mode;
        memset(&ext,0,sizeof(ext));
        buf[0]=0; sent=attempts=pollStarts=writes=count=0;now=cookie=0;
        ULONGLONG args[10]={mode==0?1:mode==1?18:11}, out[4]={0};
        LONGLONG rc=ExecuteSmcWithWaitq(&ext,0,mode==2?0x02002801u:0x02000205u,1,args,out);
        int limited=requested>=CAP;
        assert(attempts==(limited?CAP:requested+1));
        assert(rc==((limited && mode!=POLLING)?-1:0));
        assert(!ext.SmcMutex && writes==2);
        if(mode==POLLING)assert(pollStarts==1+limited);
        printf("%d,%u,%u,%u,%lld,%u\n",mode,requested,attempts,count,(long long)rc,pollStarts);
        fputs(buf,stderr);
    }
    return 0;
}
