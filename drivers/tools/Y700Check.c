/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Standalone ARM64 report. No shell, helper programs, setup, or hardware probes.
 * The only output file is a new report next to the program or in TEMP.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <winioctl.h>
#include <cfgmgr32.h>
#include <setupapi.h>
#include <wincrypt.h>
#include "../common/api.h"
#include "check.inc"

#define USB_V6 L"F70FE61CB9451C9D05DB8E55D36AB68D7688A53703657E0E8630339A1024157C"
#define CCS L"SYSTEM\\CurrentControlSet\\"
#define COUNT(a) (sizeof(a)/sizeof((a)[0]))
typedef struct {
    const WCHAR *name,*id;
    GUID guid;
    int store,present,started,bound,control;
    ULONG problem;
    Diagnostics cache;
} Device;
static Device tp={.name=L"Y700Touch",.id=L"ACPI\\YLEN7001",.guid=Y_TOUCH_GUID};
static Device bl={.name=L"Y700Backlight",.id=L"ACPI\\YLEN7002",.guid=Y_LIGHT_GUID};
static WCHAR windowsDir[MAX_PATH],reportPath[512],report[16384],message[1024];
static WCHAR line[1024],path[1024],ids[262144],value[1024];
static char utf8[sizeof(report)*2];
static DWORD used;
static SYSTEMTIME now;
static int hid=-1,signing=-1,protectedDisks=1;

/* Format only fixed strings, numeric fields and length-bounded system names. */
static void logline(const WCHAR *format,...) {
    va_list ap;
    va_start(ap,format);
    int n=wvsprintfW(line,format,ap);
    va_end(ap);
    if(n<0 || used+n+3>=COUNT(report)) return;
    for(int i=0;i<n;i++) report[used++]=line[i];
    report[used++]=L'\r'; report[used++]=L'\n'; report[used]=0;
}
static int starts(const WCHAR *s,const WCHAR *prefix) {
    int n=lstrlenW(prefix);
    return lstrlenW(s)>=n && CompareStringOrdinal(s,n,prefix,n,TRUE)==CSTR_EQUAL;
}
static const WCHAR *yesno(int state) {
    return state<0?L"unknown":state?L"yes":L"no";
}
static DWORD regNumber(const WCHAR *key,const WCHAR *name) {
    DWORD v,n=sizeof(v);
    LONG rc=RegGetValueW(HKEY_LOCAL_MACHINE,key,name,RRF_RT_REG_DWORD,NULL,&v,&n);
    if(rc) { logline(L"%s=unknown winerr=%lu",name,rc); return MAXDWORD; }
    logline(L"%s=0x%lX",name,v);
    return v;
}
static void certificates(void) {
    logline(L"package_cert=%s",CERT_ID);
    for(int i=0;i<2;i++) {
        const WCHAR *name=i?L"TrustedPublisher":L"ROOT";
        HCERTSTORE s=CertOpenStore(CERT_STORE_PROV_SYSTEM_W,0,0,CERT_SYSTEM_STORE_LOCAL_MACHINE |
            CERT_STORE_READONLY_FLAG | CERT_STORE_OPEN_EXISTING_FLAG,name);
        if(!s) { logline(L"LocalMachine\\%s=unknown winerr=%lu",name,GetLastError()); continue; }
        CRYPT_HASH_BLOB hash={sizeof(certId),certId};
        PCCERT_CONTEXT c=CertFindCertificateInStore(s,X509_ASN_ENCODING,0,CERT_FIND_SHA1_HASH,&hash,NULL);
        DWORD e=c?0:GetLastError();
        logline(L"LocalMachine\\%s=%s lookup=0x%08lX",name,c?L"found":e==(DWORD)CRYPT_E_NOT_FOUND?L"absent":L"unknown",e);
        if(c) CertFreeCertificateContext(c);
        CertCloseStore(s,0);
    }
}
static void systemInfo(void) {
    logline(L"Y700Check 0.1.1 ARM64  %04u-%02u-%02u %02u:%02u:%02u",now.wYear,now.wMonth,now.wDay,now.wHour,now.wMinute,now.wSecond);
    HKEY k;
    LONG pe=RegOpenKeyExW(HKEY_LOCAL_MACHINE,CCS L"Control\\MiniNT",0,KEY_READ,&k);
    if(!pe) RegCloseKey(k);
    DWORD bytes=64;
    if(RegGetValueW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",L"CurrentBuildNumber",
                    RRF_RT_REG_SZ,NULL,value,&bytes)) value[0]=0;
    logline(L"WinPE=%s build=%s",yesno(!pe),value);
    regNumber(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",L"UBR");
    SYSTEM_CODEINTEGRITY_INFORMATION ci={sizeof(ci),0};
    NTSTATUS nt=NtQuerySystemInformation(SystemCodeIntegrityInformation,&ci,sizeof(ci),NULL);
    if(nt>=0) signing=!!(ci.CodeIntegrityOptions&CODEINTEGRITY_OPTION_TESTSIGN);
    logline(L"testsigning=%s CodeIntegrity=0x%08lX query=0x%08lX",yesno(signing),ci.CodeIntegrityOptions,nt);
    regNumber(CCS L"Control\\SecureBoot\\State",L"UEFISecureBootEnabled");
    certificates();
    const WCHAR *deps[]={L"System32\\drivers\\vhf.sys",L"System32\\drivers\\mshidkmdf.sys",
        L"System32\\drivers\\Wdf01000.sys",L"INF\\hidvhf.inf",L"INF\\mshidkmdf.inf"};
    for(unsigned i=0;i<COUNT(deps);i++) {
        wsprintfW(path,L"%s\\%s",windowsDir,deps[i]);
        logline(L"%s=%s",deps[i],GetFileAttributesW(path)!=INVALID_FILE_ATTRIBUTES?L"found":L"missing or inaccessible");
    }
}
static void diskInfo(void) {
    logline(L"\r\n[Disk protection]");
    if(regNumber(CCS L"Services\\partmgr\\Parameters",L"SanPolicy")!=4) protectedDisks=0;
    for(int i=1;i<=5;i++) {
        wsprintfW(path,L"\\\\.\\PhysicalDrive%d",i);
        HANDLE h=CreateFileW(path,0,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
        GET_DISK_ATTRIBUTES a;
        DWORD n=0;
        if(h!=INVALID_HANDLE_VALUE && DeviceIoControl(h,IOCTL_DISK_GET_DISK_ATTRIBUTES,NULL,0,&a,sizeof(a),&n,NULL) && n>=sizeof(a)) {
            int off=!!(a.Attributes&DISK_ATTRIBUTE_OFFLINE),ro=!!(a.Attributes&DISK_ATTRIBUTE_READ_ONLY);
            logline(L"Disk%d offline=%d readonly=%d",i,off,ro);
            if(!off || !ro) protectedDisks=0;
        } else {
            logline(L"Disk%d unknown winerr=%lu",i,GetLastError());
            protectedDisks=0;
        }
        if(h!=INVALID_HANDLE_VALUE) CloseHandle(h);
    }
}

/* Inspect only the four existing boot files, without assigning a drive letter.
 * File presence cannot establish which entry launched this boot. */
static void bootInfo(void) {
    static const WCHAR *files[]={L"Boot\\bootaa64.efi",L"Microsoft\\Boot\\bootmgfw.efi",
        L"Boot\\UsbHostBoot.efi",L"Boot\\bootmgfw_real.efi"};
    const WCHAR *prefix=L"\\Device\\HarddiskVolume";
    DWORD cb=128;
    LONG rc=RegGetValueW(HKEY_LOCAL_MACHINE,L"SYSTEM\\Setup",L"SystemPartition",RRF_RT_REG_SZ,NULL,value,&cb);
    logline(L"\r\n[Boot files - inventory only]");
    if(rc || !starts(value,prefix)) { logline(L"SystemPartition=unknown rc=%ld",rc); return; }
    const WCHAR *p=value+lstrlenW(prefix);
    if(!*p) return;
    for(;*p;p++) if(*p<L'0' || *p>L'9') return;
    for(unsigned i=0;i<COUNT(files);i++) {
        wsprintfW(path,L"\\\\?\\GLOBALROOT%s\\EFI\\%s",value,files[i]);
        HANDLE h=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,0,NULL);
        if(h==INVALID_HANDLE_VALUE) { logline(L"%s open_error=%lu",files[i],GetLastError()); continue; }
        LARGE_INTEGER len;
        if(!GetFileSizeEx(h,&len) || len.QuadPart<=0 || len.QuadPart>16*1024*1024) {
            logline(L"%s unexpected_size",files[i]); CloseHandle(h); continue;
        }
        BYTE *data=HeapAlloc(GetProcessHeap(),0,len.LowPart);
        BYTE digest[32]; DWORD read=0,size=sizeof(digest);
        if(data && ReadFile(h,data,len.LowPart,&read,NULL) && read==len.LowPart &&
           CryptHashCertificate2(L"SHA256",0,NULL,data,read,digest,&size) && size==32) {
            WCHAR hex[65];
            for(unsigned n=0;n<32;n++) wsprintfW(hex+n*2,L"%02X",digest[n]);
            logline(L"%s bytes=%lu sha256=%s match=%s",files[i],read,hex,
                !lstrcmpW(hex,USB_V6)?L"UsbHost-v6":!lstrcmpW(hex,TEST_EFI)?L"Y7Drivers":L"other");
        } else logline(L"%s read_or_hash_failed",files[i]);
        if(data) HeapFree(GetProcessHeap(),0,data);
        CloseHandle(h);
    }
}

static void package(Device *d) {
    WIN32_FIND_DATAW fd;
    static const WCHAR *repo=L"System32\\DriverStore\\FileRepository";
    wsprintfW(path,L"%s\\%s\\%s.inf_arm64_*",windowsDir,repo,d->name);
    HANDLE h=FindFirstFileW(path,&fd);
    if(h==INVALID_HANDLE_VALUE) {
        DWORD err=GetLastError();
        if(err!=ERROR_FILE_NOT_FOUND) d->store=-1;
        logline(L"%s store=%s find_error=%lu",d->name,yesno(d->store),err);
        return;
    }
    d->store=-1;
    do {
        if(!(fd.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)) continue;
        wsprintfW(path,L"%s\\%s\\%s\\%s.inf",windowsDir,repo,fd.cFileName,d->name);
        if(SetupGetInfPublishedNameW(path,value,MAX_PATH,NULL)) {
            d->store=1;
            logline(L"%s store=yes published=%s",d->name,value);
        } else logline(L"%s store=unconfirmed setup_error=%lu",d->name,GetLastError());
    } while(FindNextFileW(h,&fd));
    FindClose(h);
}
static void cachedStatus(Device *d,WCHAR *id) {
    if(!d->started || !d->bound) return;
    CONFIGRET cr=CM_Get_Device_Interface_ListW(&d->guid,id,path,COUNT(path),CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if(cr!=CR_SUCCESS || !*path) { logline(L"interface=missing cm=%lu",cr); return; }
    // Y_CONTROL requires this access mask, even for a Y_STATUS request.
    HANDLE h=CreateFileW(path,GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
    if(h==INVALID_HANDLE_VALUE) { logline(L"interface_open_error=%lu",GetLastError()); return; }
    Request req={Y_VERSION,Y_STATUS,0}; Diagnostics *a=&d->cache;
    DWORD n=0;
    if(!DeviceIoControl(h,Y_CONTROL,&req,sizeof(req),a,sizeof(*a),&n,NULL)) logline(L"status_error=%lu",GetLastError());
    else if(n!=sizeof(*a) || a->version!=Y_VERSION) logline(L"status=ABI_mismatch");
    else {
        d->control=1;
        logline(L"%s cached_status=ok result=%u",d->name,a->result);
        if(d==&tp) {
            logline(L"running=%u trim=%02X-%02X-%02X-%02X-%02X-%02X cascade=%02X boot=%02X fw=%02X",
                a->running,a->id[0],a->id[1],a->id[2],a->id[3],a->id[4],a->id[5],a->cascade,a->boot,a->firmware);
            logline(L"bytes=%u elapsed_ms=%u good=%u bad=%u reports=%u contacts=%u irq=%u vhf=0x%08X",
                a->bytesSent,a->elapsedMs,a->good,a->bad,a->reports,a->contacts,a->irq,a->hidError);
        } else logline(L"id=%02X previous=%u level=%u",a->id[0],a->previous,a->level);
        logline(L"saved_ctl=%08X %08X %08X %08X %08X inputs=%02X",
            a->ctl[0],a->ctl[1],a->ctl[2],a->ctl[3],a->ctl[4],a->levels);
    }
    CloseHandle(h);
}
static void devices(void) {
    logline(L"\r\n[Driver packages and present devices]");
    package(&tp); package(&bl);
    CONFIGRET cr=CM_Get_Device_ID_ListW(NULL,ids,COUNT(ids),CM_GETIDLIST_FILTER_PRESENT);
    if(cr!=CR_SUCCESS) { tp.present=bl.present=-1; logline(L"enumeration_error=%lu",cr); return; }
    hid=0;
    for(WCHAR *s=ids;*s;s+=lstrlenW(s)+1) {
        Device *d=starts(s,L"ACPI\\YLEN7001\\")?&tp:starts(s,L"ACPI\\YLEN7002\\")?&bl:NULL;
        if(!d && !starts(s,L"HID\\HID_DEVICE_SYSTEM_VHF\\")) continue;
        DEVINST dev; ULONG flags=0,problem=0,bytes=sizeof(value),type;
        cr=CM_Locate_DevNodeW(&dev,s,CM_LOCATE_DEVNODE_NORMAL);
        if(cr==CR_SUCCESS) cr=CM_Get_DevNode_Status(&flags,&problem,dev,0);
        if(cr!=CR_SUCCESS) {
            if(d) { d->present=1; logline(L"%s status_query_error=%lu",d->id,cr); }
            else hid=-1;
            continue;
        }
        if(!d) {
            if(CM_Get_DevNode_Registry_PropertyW(dev,CM_DRP_HARDWAREID,&type,value,&bytes,0)!=CR_SUCCESS || type!=REG_MULTI_SZ) continue;
            value[COUNT(value)-1]=value[COUNT(value)-2]=0;
            for(WCHAR *v=value;*v;v+=lstrlenW(v)+1) if(starts(v,L"HID\\VID_1209&PID_7001")) {
                hid=!!(flags&DN_STARTED);
                logline(L"HID VID_1209&PID_7001 started=%d problem=%lu",hid,problem);
            }
            continue;
        }
        d->present=1; d->problem=problem; d->started=!!(flags&DN_STARTED);
        bytes=256;
        if(CM_Get_DevNode_Registry_PropertyW(dev,CM_DRP_SERVICE,&type,value,&bytes,0)!=CR_SUCCESS || type!=REG_SZ) value[0]=0;
        value[127]=0;
        d->bound=!lstrcmpiW(value,d->name);
        logline(L"%s present=yes started=%d problem=%lu flags=0x%08lX service=%s",d->id,d->started,problem,flags,value);
        cachedStatus(d,s);
    }
    if(!tp.present) logline(L"%s present=no",tp.id);
    if(!bl.present) logline(L"%s present=no",bl.id);
    logline(L"touch_hid_started=%s",yesno(hid));
}
static const WCHAR *state(Device *d) {
    if(d->present<0) return L"设备枚举失败";
    if(!d->present) return L"缺少 ACPI 设备";
    if(!d->bound) return L"检测到设备，未绑定本驱动";
    if(!d->started) return L"驱动未启动";
    if(!d->control) return L"已启动，无法读取状态";
    if(d->cache.result) return L"已启动，上次操作异常";
    if(d==&tp) return d->cache.running?L"驱动已启动，正在采样":L"驱动已启动，尚未采样";
    return d->cache.id[0]?L"驱动已启动，有缓存记录":L"驱动已启动，尚未调光";
}
static const WCHAR *stored(Device *d) {
    return d->store==1?L"已入库":d->store==0?L"未找到包":L"入库状态未知";
}
static void summary(void) {
    const WCHAR *advice,*code;
    if(tp.present<0 || bl.present<0) {
        code=L"ENUM_ERROR"; advice=L"未能查询设备列表，请核对报告中的错误码。";
    } else if(!tp.present && !bl.present) {
        code=L"NO_ACPI"; advice=L"本次启动未发现两个 ACPI 设备。请先核对 WOA 的 SSDT 测试入口，无需反复装 INF。";
    } else if(!tp.present || !bl.present) {
        code=L"PARTIAL_ACPI"; advice=L"仅找到一个 ACPI 设备。请先核对设备表，不要重复加载。";
    } else if(!tp.control || !bl.control) {
        code=L"CHECK_DRIVER"; advice=L"设备已出现。请核对驱动绑定、问题代码、测试签名和证书。";
    } else if(tp.cache.result || bl.cache.result) {
        code=L"LAST_ERROR"; advice=L"已读到驱动缓存的错误，请保留报告并暂停测试。";
    } else if(hid!=1) {
        code=L"CHECK_HID"; advice=L"两个驱动可响应，尚未确认触摸屏 HID 已启动。";
    } else {
        code=L"INTERFACES_OK"; advice=L"两个驱动均可响应。此检查只读缓存，未验证芯片通信。";
    }
    wsprintfW(message,L"触控   %s  ·  %s\r\n背光   %s  ·  %s\r\n\r\n%s\r\n%s\r\n\r\n测试签名%s，磁盘保护%s。",
        stored(&tp),state(&tp),stored(&bl),state(&bl),code,advice,
        signing<0?L"未知":signing?L"已开启":L"未开启",protectedDisks?L"已确认":L"未确认，请先暂停硬件测试");
    logline(L"\r\n[Summary]\r\n%s",message);
}
static int saveReport(void) {
    int len=WideCharToMultiByte(CP_UTF8,0,report,used,utf8+3,sizeof(utf8)-3,NULL,NULL);
    if(!len) return 0;
    utf8[0]=(char)0xef; utf8[1]=(char)0xbb; utf8[2]=(char)0xbf;
    for(int i=0;i<2;i++) {
        DWORD n=i?GetTempPathW(MAX_PATH,path):GetModuleFileNameW(NULL,path,MAX_PATH);
        if(!n || n>=MAX_PATH) continue;
        while(n && path[n-1]!=L'\\') n--;
        if(!n) continue;
        path[n]=0;
        wsprintfW(reportPath,L"%sY700-report-%04u%02u%02u-%02u%02u%02u-%03u-%lu.txt",path,
            now.wYear,now.wMonth,now.wDay,now.wHour,now.wMinute,now.wSecond,now.wMilliseconds,GetCurrentProcessId());
        HANDLE f=CreateFileW(reportPath,GENERIC_WRITE,FILE_SHARE_READ,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
        if(f==INVALID_HANDLE_VALUE) continue;
        DWORD written=0;
        BOOL ok=WriteFile(f,utf8,len+3,&written,NULL);
        if(CloseHandle(f) && ok && written==(DWORD)len+3) return 1;
    }
    return 0;
}
void entry(void) {
    const WCHAR *p=GetCommandLineW();
    if(*p==L'"') { p++; while(*p && *p!=L'"') p++; if(*p) p++; }
    else while(*p && *p!=L' ' && *p!=L'\t') p++;
    while(*p==L' ' || *p==L'\t') p++;
    int silent=!lstrcmpiW(p,L"/quiet");
    GetLocalTime(&now);
    if(!GetWindowsDirectoryW(windowsDir,MAX_PATH)) ExitProcess(2);
    systemInfo(); devices(); diskInfo(); bootInfo(); summary();
    int saved=saveReport();
    if(!silent) {
        wsprintfW(line,L"%s\r\n\r\n%s\r\n%s",message,saved?L"报告已保存":L"无法保存报告，请截图并移到可写目录重试。",saved?reportPath:L"");
        MessageBoxW(NULL,line,L"Y700 驱动检查  ·  ARM64",MB_OK|MB_SETFOREGROUND|
            (saved && tp.control && bl.control && protectedDisks && !tp.cache.result && !bl.cache.result && hid==1?MB_ICONINFORMATION:MB_ICONWARNING));
    }
    ExitProcess(saved?0:1);
}
