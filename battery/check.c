/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cfgmgr32.h>
#include <winioctl.h>
#include <batclass.h>
#include <shellapi.h>
#include "meter.h"
static GUID diag=METER_GUID;
static WCHAR paths[4096],logPath[512],line[1024],summary[512],report[8192];
static char out[32768];
static const WCHAR *phases[]={L"Off",L"Discover",L"NoTable",L"NoPartition",L"InvalidLayout",
    L"WaitAdsp",L"MutexBusy",L"NeedFifo",L"LinkBusy",L"Negotiating",L"ChannelWait",
    L"Reading",L"Fresh",L"InvalidSample",L"Stale",L"LinkLost"};
static void logMsg(const WCHAR *fmt,...) {
    va_list args; va_start(args,fmt); wvsprintfW(line,fmt,args); va_end(args);
    if(lstrlenW(report)+lstrlenW(line)<8188) { lstrcatW(report,line); lstrcatW(report,L"\r\n"); }
}
static void checkAcpi(void) {
#ifdef Y700_ROOT
    CONFIGRET rc=CM_Get_Device_ID_ListW(L"ROOT\\Y700BATTERY",paths,4096,
        CM_GETIDLIST_FILTER_ENUMERATOR|CM_GETIDLIST_FILTER_PRESENT);
    if(rc!=CR_SUCCESS || !*paths) {
        logMsg(L"ROOT\\Y700BATTERY absent or inaccessible cm=%lu",rc);
        lstrcpyW(summary,L"Y700 battery device missing."); return;
    }
#else
    CONFIGRET rc=CM_Get_Device_ID_ListW(L"ACPI\\YLEN7004",paths,4096,
        CM_GETIDLIST_FILTER_ENUMERATOR|CM_GETIDLIST_FILTER_PRESENT);
    if(rc!=CR_SUCCESS || !*paths) {
        logMsg(L"ACPI\\YLEN7004 absent or inaccessible cm=%lu",rc);
        lstrcpyW(summary,L"未找到电池设备。请核对本次启动是否加载了带 BT00 的测试 EFI。"); return;
    }
#endif
    DEVINST dev; ULONG flags=0,code=0;
    rc=CM_Locate_DevNodeW(&dev,paths,CM_LOCATE_DEVNODE_NORMAL);
    if(!rc) rc=CM_Get_DevNode_Status(&flags,&code,dev,0);
    logMsg(L"%s cm=%lu started=%d problem=%lu",paths,rc,!!(flags&DN_STARTED),code);
    wsprintfW(summary,L"发现电池设备，暂时无法读取驱动接口。设备问题代码 %lu。",code);
}
static int collect(void) {
    checkAcpi();
    CONFIGRET rc=CM_Get_Device_Interface_ListW(&diag,NULL,paths,4096,CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if(rc || !*paths) { logMsg(L"control=missing cm=%lu",rc); return 2; }
    HANDLE h=CreateFileW(paths,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
    if(h==INVALID_HANDLE_VALUE) { logMsg(L"open_error=%lu",GetLastError()); return 3; }
    MeterReport r; DWORD n;
    if(!DeviceIoControl(h,METER_DIAG,NULL,0,&r,sizeof(r),&n,NULL) || n!=sizeof(r) || r.version!=METER_VERSION) {
        logMsg(L"diagnostic_error=%lu",GetLastError()); CloseHandle(h); return 4;
    }
    const WCHAR *phase=r.phase<sizeof(phases)/sizeof(*phases)?phases[r.phase]:L"unknown";
    logMsg(L"phase=%s valid=%u samples=%u age_ms=%u tag=%u notifications=%u",phase,r.valid,r.samples,r.ageMs,r.tag,r.published);
    logMsg(L"adsp=0x%08X items=0x%X tx=%u/%u/%u rx=%u/%u/%u",r.adspState,r.itemMask,
           r.txTail,r.txHead,r.txBytes,r.rxTail,r.rxHead,r.rxBytes);
    logMsg(L"glink tx=%u rx=%u agreed=%u channel=%u requests=%u replies=%u field=%u result=0x%08X",
           r.messagesOut,r.messagesIn,r.agreed,r.up,r.sent,r.replies,r.field,r.lastCode);
    logMsg(L"timeouts=%u invalid=%u ignored=%u",r.timeouts,r.invalid,r.ignored);
    if(r.valid) {
        const WCHAR *state=r.status==CHARGING?L"充电中":r.status==DISCHARGING?L"放电中":r.status==FULL?L"已充满":L"未充电";
        wsprintfW(summary,L"电量 %u.%02u%%    %s    %u mV\r\n外部电源%s，采样距今 %u 秒",r.soc100/100,r.soc100%100,state,(r.voltageUv+500)/1000,
                  r.online?L"已接入":L"未接入",r.ageMs/1000);
        logMsg(L"soc100=%u uV=%u status=%u online=%u",r.soc100,r.voltageUv,r.status,r.online);
        ULONG timeout=0,t=0;
        if(DeviceIoControl(h,IOCTL_BATTERY_QUERY_TAG,&timeout,sizeof(timeout),&t,sizeof(t),&n,NULL) && t) {
            BATTERY_WAIT_STATUS wait={.BatteryTag=t,.Timeout=0};
            BATTERY_STATUS bs;
            if(DeviceIoControl(h,IOCTL_BATTERY_QUERY_STATUS,&wait,sizeof(wait),&bs,sizeof(bs),&n,NULL))
                logMsg(L"BattC tag=%lu capacity=%lu power=%lu voltage=%lu",t,bs.Capacity,bs.PowerState,bs.Voltage);
            else logMsg(L"BattC status_error=%lu",GetLastError());
        } else logMsg(L"BattC tag_error=%lu",GetLastError());
    } else wsprintfW(summary,L"当前没有有效电量读数（%s）。\r\n若刚启动，请在 15 秒后重试。",phase);
    CloseHandle(h);
    return r.valid?0:5;
}
static int save(void) {
    SYSTEMTIME t; GetLocalTime(&t);
    int size=WideCharToMultiByte(CP_UTF8,0,report,lstrlenW(report),out+3,sizeof(out)-3,NULL,NULL);
    if(!size) return 0;
    out[0]=(char)0xef;out[1]=(char)0xbb;out[2]=(char)0xbf;
    for(int i=0;i<2;i++) {
        DWORD n=i?GetTempPathW(MAX_PATH,paths):GetModuleFileNameW(NULL,paths,MAX_PATH);
        if(!n || n>=MAX_PATH) continue;
        while(n && paths[n-1]!=L'\\') n--;
        if(!n) continue;
        paths[n]=0;
        wsprintfW(logPath,L"%sY700-battery-%04u%02u%02u-%02u%02u%02u-%lu.txt",paths,t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,GetCurrentProcessId());
        HANDLE f=CreateFileW(logPath,GENERIC_WRITE,FILE_SHARE_READ,NULL,CREATE_NEW,0,NULL);
        if(f==INVALID_HANDLE_VALUE) continue;
        DWORD written=0; BOOL ok=WriteFile(f,out,size+3,&written,NULL);
        if(CloseHandle(f) && ok && written==(DWORD)size+3) return 1;
    }
    return 0;
}
void entry(void) {
    int argc=0; WCHAR **argv=CommandLineToArgvW(GetCommandLineW(),&argc);
    int silent=argv && argc==2 && !lstrcmpiW(argv[1],L"/quiet");
    LocalFree(argv);
    int rc=collect();
    SYSTEM_POWER_STATUS s;
    WCHAR system[64]=L"Windows 电量未知";
    if(GetSystemPowerStatus(&s)) {
        logMsg(L"Windows percent=%u AC=%u flags=0x%02X",s.BatteryLifePercent,s.ACLineStatus,s.BatteryFlag);
        if(s.BatteryLifePercent<=100) wsprintfW(system,L"Windows 电量 %u%%",s.BatteryLifePercent);
    }
    logMsg(L"%s\r\n%s",summary,system);
    int ok=save();
    if(!silent) {
        wsprintfW(line,L"%s\r\n%s\r\n\r\n%s\r\n%s",summary,system,ok?L"报告已保存":L"报告写入失败，请截图",ok?logPath:L"");
        MessageBoxW(NULL,line,L"Y700 电池检查",MB_OK|MB_SETFOREGROUND|(rc?MB_ICONWARNING:MB_ICONINFORMATION));
    }
    ExitProcess(ok?rc:6);
}
