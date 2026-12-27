/* Y700R5Epoch. A LocalService event subscriber with no device access.
 * This process never powers a display on/off. No timers or polling. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winevt.h>
#include "Epoch.h"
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
static DWORD Run(HANDLE available,EVT_HANDLE sub) {
    HANDLE wait[2]={quit,available};
    for (;;) {
        DWORD rc=WaitForMultipleObjects(2,wait,FALSE,INFINITE);
        if (rc==WAIT_OBJECT_0) return ERROR_SUCCESS;
        if (rc!=WAIT_OBJECT_0+1) return GetLastError();
        if (!ResetEvent(available)) return GetLastError();
        while (!stopping) {
            EVT_HANDLE e=NULL;
            DWORD n=0;
            if (!EvtNext(sub,1,&e,0,0,&n)) {
                rc=GetLastError();
                if (rc==ERROR_NO_MORE_ITEMS || rc==ERROR_TIMEOUT) break;
                return rc;
            }
            rc=Publish(e);
            EvtClose(e);
            if (rc!=ERROR_SUCCESS) (void)RegDeleteValueW(session,EPOCH_VALUE);
            (void)RegSetValueExW(session,L"LastResult",0,REG_DWORD,(const BYTE *)&rc,sizeof(rc));
        }
    }
}
static void WINAPI MainService(DWORD argc,LPWSTR *argv) {
    (void)argc; (void)argv;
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
    sub=EvtSubscribe(NULL,available,L"System",filter,NULL,NULL,NULL,EvtSubscribeToFutureEvents);
    if (!sub) {code=GetLastError(); goto done;}
    code=RegSetValueExW(session,L"StartedQpc",0,REG_QWORD,(const BYTE *)&born,sizeof(born));
    if (code!=ERROR_SUCCESS) goto done;
    Status(SERVICE_RUNNING,0);
    code=Run(available,sub);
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
