/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cfgmgr32.h>
#include <shellapi.h>
#include <winioctl.h>
#include "../common/api.h"
static const GUID touch=Y_TOUCH_GUID,light=Y_LIGHT_GUID;
static const char *errors[]={"ok","bus-busy","gpio-owner","gpio-mux","unexpected-id","cascade","sram-timeout","boot-timeout","invalid-fw-info","recovery","bad-frames","vhf-submit","i2c-nack-or-timeout","invalid-range","readback-failed-restored","restore-unconfirmed","not-running","cancelled","panel-off"};
static WCHAR paths[1024];
static char line[1024];
static void print(const char *s) {
    DWORD n=0; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),s,(DWORD)lstrlenA(s),&n,NULL);
}
static int equal(const WCHAR *a,const WCHAR *b) { return !lstrcmpiW(a,b); }
static int number(const WCHAR *s,unsigned *out) {
    unsigned v=0; if(!*s) return 0;
    while(*s) { if(*s<L'0' || *s>L'9' || v>409) return 0; v=v*10+(*s++-L'0'); }
    *out=v; return 1;
}
static int usage(void) {
    print("Y700 TB322FU ARM64 - elevated terminal\r\n"
          "  Y700Ctl touch status|probe|start|stop|watch\r\n"
          "  Y700Ctl touch flip 0|1\r\n"
          "  Y700Ctl light status|probe\r\n"
          "  Y700Ctl light set 10..4095\r\n"
          "status uses cached data only. Touch probe resets the controller.\r\n");
    return 2;
}
static int fail(const char *api,DWORD err) {
    wsprintfA(line,"%s failed (0x%08lx). Check elevation, ACPI and driver status.\r\n",api,err); print(line);
    return 3;
}
static int run(int count,WCHAR **args) {
    if(count<3 || count>4) return usage();
    int isTouch=equal(args[1],L"touch");
    if(!isTouch && !equal(args[1],L"light")) return usage();
    Request req={Y_VERSION,Y_STATUS,0}; int watch=0;
    if(count==4) {
        if(!number(args[3],&req.value)) return usage();
        if(isTouch && equal(args[2],L"flip") && req.value<=1) req.command=Y_FLIP;
        else if(!isTouch && equal(args[2],L"set") && req.value>=10 && req.value<=4095) req.command=Y_LEVEL;
        else return usage();
    } else if(equal(args[2],L"probe")) req.command=Y_PROBE;
    else if(isTouch && equal(args[2],L"start")) req.command=Y_START;
    else if(isTouch && equal(args[2],L"stop")) req.command=Y_STOP;
    else if(isTouch && equal(args[2],L"watch")) watch=1;
    else if(!equal(args[2],L"status")) return usage();
    CONFIGRET cr=CM_Get_Device_Interface_ListW((LPGUID)(isTouch?&touch:&light),NULL,paths,1024,CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if(cr!=CR_SUCCESS) return fail("CM_Get_Device_Interface_List",cr);
    if(!*paths) { print(isTouch ? "No touch interface (ACPI YLEN7001).\r\n" : "No backlight interface (ACPI YLEN7002).\r\n"); return 3; }
    HANDLE h=CreateFileW(paths,GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
    if(h==INVALID_HANDLE_VALUE) return fail("CreateFile",GetLastError());
    if(req.command==Y_START) print("Uploading TB322FU CSOT image to volatile SRAM. Keep the tablet awake...\r\n");
    int exitCode=0;
    do {
        Diagnostics d; DWORD got=0;
        if(!DeviceIoControl(h,Y_CONTROL,&req,sizeof(req),&d,sizeof(d),&got,NULL)) { exitCode=fail("DeviceIoControl",GetLastError()); break; }
        if(got!=sizeof(d) || d.version!=Y_VERSION) { exitCode=fail("ABI",got); break; }
        const char *why=d.result<sizeof(errors)/sizeof(*errors)?errors[d.result]:"unknown";
        if(isTouch) {
            wsprintfA(line,"touch result=%s running=%u flip=%u trim=%02X-%02X-%02X-%02X-%02X-%02X cascade=%02X boot=%02X FW=%02X wide=%u\r\n"
                      "SRAM=%u bytes time=%u ms good=%u bad=%u reports=%u contacts=%u last=(%u,%u) irq=%u vhf=0x%08X\r\n",
                      why,d.running,d.flip,d.id[0],d.id[1],d.id[2],d.id[3],d.id[4],d.id[5],d.cascade,d.boot,d.firmware,d.wide,
                      d.bytesSent,d.elapsedMs,d.good,d.bad,d.reports,d.contacts,d.lastX,d.lastY,d.irq,d.hidError);
        } else wsprintfA(line,"light result=%s id=%02X previous=%u level=%u\r\n",why,d.id[0],d.previous,d.level);
        print(line);
        if(!watch) {
            wsprintfA(line,"saved GPIO ctl=%08X %08X %08X %08X %08X input-mask=%02X\r\n",d.ctl[0],d.ctl[1],d.ctl[2],d.ctl[3],d.ctl[4],d.levels); print(line);
        }
        if(d.result) { exitCode=4; break; }
        if(!watch || !d.running) break;
        Sleep(500);
    } while(1);
    CloseHandle(h); return exitCode;
}
void entry(void) {
    int n=0; WCHAR **argv=CommandLineToArgvW(GetCommandLineW(),&n);
    int rc=argv?run(n,argv):2; LocalFree(argv); ExitProcess(rc);
}
