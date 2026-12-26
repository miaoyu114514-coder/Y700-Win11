/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Register exactly one test device. The driver INF must already be staged. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>

#ifdef ID_ONLY
static GUID speakers={0x4d36e97d,0xe325,0x11ce,{0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
#else
static GUID speakers={0x4d36e96c,0xe325,0x11ce,{0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
#endif
static const WCHAR hw[]=L"ROOT\\Y700AUDIO\0";
static WCHAR val[512];
static int board(const WCHAR *k,const WCHAR *expected) {
    DWORD n=sizeof(val);
    return !RegGetValueW(HKEY_LOCAL_MACHINE,L"HARDWARE\\DESCRIPTION\\System\\BIOS",k,
        RRF_RT_REG_SZ,NULL,val,&n) && !lstrcmpiW(val,expected);
}
static int present(const WCHAR *id) {
    CONFIGRET rc=CM_Get_Device_ID_ListW(id,val,512,CM_GETIDLIST_FILTER_ENUMERATOR|CM_GETIDLIST_FILTER_PRESENT);
    if(rc==CR_NO_SUCH_DEVNODE) return 0;
    return rc==CR_SUCCESS?!!val[0]:-1;
}
void entry(void) {
    if(!board(L"SystemManufacturer",L"Lenovo") || !board(L"SystemProductName",L"Y700") ||
       !board(L"SystemFamily",L"SM8750P") || present(L"ACPI\\YLEN7001")!=1 || present(L"ACPI\\YLEN7002")!=1) ExitProcess(10);
    if(present(L"ROOT\\Y700BATTERY")!=1 || present(L"ACPI\\YLEN7003")!=1 || present(L"ROOT\\Y700AUDIO")!=0) ExitProcess(11);
    HDEVINFO set=SetupDiCreateDeviceInfoList(&speakers,NULL);
    if(set==INVALID_HANDLE_VALUE) ExitProcess(GetLastError());
    SP_DEVINFO_DATA dev={.cbSize=sizeof(dev)};
    BOOL ok=SetupDiCreateDeviceInfoW(set,L"Y700AUDIO",&speakers,L"Y700 TB322FU speakers",NULL,DICD_GENERATE_ID,&dev)
        && SetupDiSetDeviceRegistryPropertyW(set,&dev,SPDRP_HARDWAREID,(const BYTE *)hw,sizeof(hw))
        && SetupDiCallClassInstaller(DIF_REGISTERDEVICE,set,&dev);
    DWORD err=ok?0:GetLastError();
    SetupDiDestroyDeviceInfoList(set);
    ExitProcess(err);
}
