/* Y700R5Epoch. A LocalService event subscriber with no device access.
 * This process never powers a display on/off. Normal operation waits for notifications without polling. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winevt.h>
#include "../r5/Epoch.h"
static const WCHAR filter[] =
    L"*[System[Provider[@Name='Microsoft-Windows-Kernel-Power'] and EventID=506]]";
static const GUID power = {0x331c3b3a,0x2005,0x44c2,{0xac,0x5e,0x77,0x22,0x0c,0x37,0xd6,0xb4}};
static SERVICE_STATUS_HANDLE control;
static HANDLE quit;
static HKEY session;
static EVT_HANDLE context;
static EVT_VARIANT fields[256];
static LONGLONG born;
static LONGLONG freq;
static LONGLONG last;
static volatile LONG stopping;

static void Status(DWORD state,DWORD code) {
    SERVICE_STATUS s;
    s.dwServiceType=SERVICE_WIN32_OWN_PROCESS;
    s.dwCurrentState=state;
    s.dwControlsAccepted=state==SERVICE_RUNNING?SERVICE_ACCEPT_STOP|SERVICE_ACCEPT_SHUTDOWN:0;
    s.dwWin32ExitCode=code;
    s.dwServiceSpecificExitCode=0;
    s.dwCheckPoint=state==SERVICE_START_PENDING || state==SERVICE_STOP_PENDING?1:0;
    s.dwWaitHint=s.dwCheckPoint?5000:0;
    SetServiceStatus(control,&s);
}
static DWORD WINAPI Handle(DWORD what,DWORD kind,LPVOID data,LPVOID arg) {
    (void)kind; (void)data; (void)arg;
    if (what==SERVICE_CONTROL_STOP || what==SERVICE_CONTROL_SHUTDOWN) {
        if (!InterlockedExchange(&stopping,1)) {
            Status(SERVICE_STOP_PENDING,0);
            SetEvent(quit);
        }
        return NO_ERROR;
    }
    return what==SERVICE_CONTROL_INTERROGATE?NO_ERROR:ERROR_CALL_NOT_IMPLEMENTED;
}

static int Provider(const GUID *g) {
    if (!g || g->Data1!=power.Data1 || g->Data2!=power.Data2 || g->Data3!=power.Data3) return 0;
    for (unsigned i=0;i<8;++i) if (g->Data4[i]!=power.Data4[i]) return 0;
    return 1;
}
static DWORD Publish(EVT_HANDLE e) {
    DWORD n=0,count=0;
    if (!EvtRender(context,e,EvtRenderEventValues,sizeof(fields),fields,&n,&count)) return GetLastError();
    if (count<=EvtSystemProcessID ||
        fields[EvtSystemEventID].Type!=EvtVarTypeUInt16 ||
        fields[EvtSystemProcessID].Type!=EvtVarTypeUInt32 ||
        fields[EvtSystemProviderGuid].Type!=EvtVarTypeGuid ||
        fields[EvtSystemTimeCreated].Type!=EvtVarTypeFileTime ||
        fields[EvtSystemEventRecordId].Type!=EvtVarTypeUInt64 ||
        !Provider(fields[EvtSystemProviderGuid].GuidVal)) return ERROR_INVALID_DATA;
    FILETIME ft;
    LARGE_INTEGER stamp;
    R5_RECEIPT r;
    GetSystemTimePreciseAsFileTime(&ft);
    QueryPerformanceCounter(&stamp);
    LONGLONG utc=((LONGLONG)ft.dwHighDateTime<<32)|ft.dwLowDateTime;
    if (!R5MakeReceipt(&r,freq,born,stamp.QuadPart,utc,
                       fields[EvtSystemTimeCreated].FileTimeVal,fields[EvtSystemEventRecordId].UInt64Val,
                       fields[EvtSystemProcessID].UInt32Val,fields[EvtSystemEventID].UInt16Val) ||
        r.EventQpc<=last) return ERROR_INVALID_TIME;
    DWORD rc=RegSetValueExW(session,EPOCH_VALUE,0,REG_BINARY,(const BYTE *)&r,sizeof(r));
    if (rc==ERROR_SUCCESS) last=r.EventQpc;
    return rc;
}
/* Pull subscriptions on this Windows build must have a read outstanding.
 * A successfully created handle is not sufficient to start notifications.
 * Drain immediately to ERROR_NO_MORE_ITEMS before declaring readiness. */
static DWORD Put32(LPCWSTR name,DWORD v) {
    return RegSetValueExW(session,name,0,REG_DWORD,(const BYTE *)&v,sizeof(v));
}
static DWORD Put64(LPCWSTR name,LONGLONG v) {
    return RegSetValueExW(session,name,0,REG_QWORD,(const BYTE *)&v,sizeof(v));
}
static DWORD probes;
static ULONGLONG previous;
static DWORD ProofOnly(EVT_HANDLE e) {
    DWORD n=0,fieldsOut=0;
    if(!EvtRender(context,e,EvtRenderEventValues,sizeof(fields),fields,&n,&fieldsOut))return GetLastError();
    if(fieldsOut<=EvtSystemEventRecordId || fields[EvtSystemEventID].Type!=EvtVarTypeUInt16 ||
       fields[EvtSystemEventID].UInt16Val!=400 || fields[EvtSystemEventRecordId].Type!=EvtVarTypeUInt64)
        return ERROR_INVALID_DATA;
    ULONGLONG id=fields[EvtSystemEventRecordId].UInt64Val;
    if(id<=previous) return ERROR_INVALID_DATA;
    DWORD rc=Put64(probes==0?L"TestFirst":L"TestSecond",(LONGLONG)id);
    if (rc) return rc;
    previous=id;
    return Put32(L"TestCount",++probes);
}
static DWORD Drain(HANDLE ready,EVT_HANDLE sub,BOOL proof) {
    if (!ResetEvent(ready)) return GetLastError();
    for (DWORD tries=0; !stopping; ) {
        EVT_HANDLE e=NULL;
        DWORD n=0;
        if (!EvtNext(sub,1,&e,200,0,&n)) {
            DWORD error=GetLastError();
            if (error==ERROR_NO_MORE_ITEMS) return ERROR_SUCCESS;
            if (error==ERROR_TIMEOUT && ++tries<=2) continue;
            return error;
        }
        if (!e || n!=1) {if (e) EvtClose(e); return ERROR_INVALID_DATA;}
        tries=0;
        if (proof) {
            /* Isolated startup check. There is no write to Enter506 here. */
            DWORD rc=ProofOnly(e);
            EvtClose(e);
            if (rc || probes>=2) return rc;
        } else {
            DWORD rc=Publish(e);
            EvtClose(e);
            if (rc!=ERROR_SUCCESS) (void)RegDeleteValueW(session,EPOCH_VALUE);
            DWORD stored=Put32(L"LastResult",rc);
            if (stored) return stored;
        }
    }
    return ERROR_SUCCESS;
}
static BOOL ProofRequested(DWORD count,LPWSTR *args) {
    if(count!=2 || !args || !args[1])return FALSE;
    const WCHAR expected[]=L"VerifyOnce";
    for(unsigned i=0;i<sizeof(expected)/sizeof(WCHAR);i++)
        if(args[1][i]!=expected[i])return FALSE;
    return TRUE;
}
static DWORD Run(HANDLE available,EVT_HANDLE sub,BOOL proof) {
    HANDLE ready=NULL;
    EVT_HANDLE test=NULL;
    DWORD rc=0;
    LONGLONG until=born+R5_HZ*45;
    if (proof) {
        ready=CreateEventW(NULL,TRUE,FALSE,NULL);
        if(!ready)return GetLastError();
        test=EvtSubscribe(NULL,ready,L"Windows PowerShell",L"*[System[Provider[@Name='PowerShell'] and EventID=400]]",
                          NULL,NULL,NULL,EvtSubscribeToFutureEvents);
        if(!test){rc=GetLastError();goto done;}
        rc=Put32(L"TestCount",0);
        if(!rc) rc=Drain(ready,test,TRUE);
        if(rc)goto done;
    }
    Status(SERVICE_RUNNING,0);
    for (;;) {
        DWORD timeout=INFINITE;
        if (test) {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            if (probes>=2 || now.QuadPart>=until) {
                EvtClose(test);test=NULL;
                CloseHandle(ready);ready=NULL;
                (void)Put32(L"TestClosed",1);
            } else timeout=(DWORD)((until-now.QuadPart+R5_MS-1)/R5_MS);
        }
        HANDLE wait[3]={quit,available,ready};
        DWORD signal=WaitForMultipleObjects(test?3:2,wait,FALSE,timeout);
        if(signal==WAIT_OBJECT_0)break;
        if(signal==WAIT_TIMEOUT && test)continue;
        if(signal==WAIT_OBJECT_0+1) rc=Drain(available,sub,FALSE);
        else if(signal==WAIT_OBJECT_0+2 && test) rc=Drain(ready,test,TRUE);
        else rc=GetLastError();
        if(rc)break;
    }
done:
    if(test)EvtClose(test);
    if(ready)CloseHandle(ready);
    return rc;
}
static void WINAPI MainService(DWORD argc,LPWSTR *argv) {
    BOOL proof=ProofRequested(argc,argv);
    HANDLE available=NULL;
    EVT_HANDLE sub=NULL;
    LARGE_INTEGER q;
    DWORD code=ERROR_SUCCESS;
    control=RegisterServiceCtrlHandlerExW(EPOCH_NAME,Handle,NULL);
    if (!control) return;
    Status(SERVICE_START_PENDING,0);
    QueryPerformanceFrequency(&q);
    freq=q.QuadPart;
    if (freq!=R5_HZ) {code=ERROR_INVALID_TIME; goto done;}
    QueryPerformanceCounter(&q);
    born=q.QuadPart;
    quit=CreateEventW(NULL,TRUE,FALSE,NULL);
    if (!quit) {code=GetLastError(); goto done;}
    available=CreateEventW(NULL,TRUE,FALSE,NULL);
    if (!available) {code=GetLastError(); goto done;}
    context=EvtCreateRenderContext(0,NULL,EvtRenderContextSystem);
    if (!context) {code=GetLastError(); goto done;}
    code=RegCreateKeyExW(HKEY_LOCAL_MACHINE,EPOCH_KEY,0,NULL,REG_OPTION_VOLATILE,
                         KEY_SET_VALUE,NULL,&session,NULL);
    if (code!=ERROR_SUCCESS) goto done;
    (void)RegDeleteValueW(session,EPOCH_VALUE);
    (void)RegDeleteValueW(session,L"StartedQpc");
    (void)RegDeleteValueW(session,L"Version");
    (void)RegDeleteValueW(session,L"PrimedQpc");
    (void)RegDeleteValueW(session,L"LastResult");
    (void)RegDeleteValueW(session,L"TestFirst");
    (void)RegDeleteValueW(session,L"TestSecond");
    (void)RegDeleteValueW(session,L"TestCount");
    (void)RegDeleteValueW(session,L"TestClosed");
    sub=EvtSubscribe(NULL,available,L"System",filter,NULL,NULL,NULL,EvtSubscribeToFutureEvents);
    if (!sub) {code=GetLastError(); goto done;}
    code=Drain(available,sub,FALSE);
    if (code!=ERROR_SUCCESS) goto done;
    QueryPerformanceCounter(&q);
    code=Put64(L"PrimedQpc",q.QuadPart);
    if (!code) code=Put32(L"Version",2);
    if (!code) code=Put64(L"StartedQpc",born);
    if (code!=ERROR_SUCCESS) goto done;
    code=Run(available,sub,proof);
done:
    if (sub) EvtClose(sub);
    if (context) EvtClose(context);
    if (session) {
        (void)RegDeleteValueW(session,EPOCH_VALUE);
        (void)RegDeleteValueW(session,L"StartedQpc");
        RegCloseKey(session);
    }
    if (available) CloseHandle(available);
    if (quit) CloseHandle(quit);
    Status(SERVICE_STOPPED,code);
}
void Entry(void) {
    SERVICE_TABLE_ENTRYW table[]={{EPOCH_NAME,MainService},{NULL,NULL}};
    if (!StartServiceCtrlDispatcherW(table)) ExitProcess(GetLastError());
    ExitProcess(0);
}
