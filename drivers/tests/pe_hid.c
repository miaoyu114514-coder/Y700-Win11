/* Only query capabilities. No synthetic input and no access to the simulated GPIO pages. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
static WCHAR paths[8192];
static int check(void) {
    GUID guid; HidD_GetHidGuid(&guid);
    if(CM_Get_Device_Interface_ListW(&guid,NULL,paths,8192,CM_GET_DEVICE_INTERFACE_LIST_PRESENT)!=CR_SUCCESS) return 31;
    for(WCHAR *p=paths;*p;p+=lstrlenW(p)+1) {
        HANDLE h=CreateFileW(p,0,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
        if(h==INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES a={0}; a.Size=sizeof(a);
        if(HidD_GetAttributes(h,&a) && a.VendorID==0x1209 && a.ProductID==0x7001) {
            PHIDP_PREPARSED_DATA data=NULL;
            if(!HidD_GetPreparsedData(h,&data)) return 32;
            HIDP_CAPS caps;
            NTSTATUS st=HidP_GetCaps(data,&caps); HidD_FreePreparsedData(data);
            if(st!=HIDP_STATUS_SUCCESS || caps.UsagePage!=13 || caps.Usage!=4) return 33;
            if(caps.InputReportByteLength!=64 || caps.FeatureReportByteLength!=2) return 34;
            BYTE f[2]={2,0};
            if(!HidD_GetFeature(h,f,2)) return 35;
            CloseHandle(h);
            if(f[0]!=2 || f[1]!=10) return 36;
            return 0;
        }
        CloseHandle(h);
    }
    return 30;
}
void entry(void) {
    for(unsigned i=0;i<12;i++) {
        int rc=check();
        if(rc!=30) ExitProcess(rc);
        Sleep(500);
    }
    ExitProcess(30);
}
