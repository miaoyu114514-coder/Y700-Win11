/* VM only. Print summary after verifying the diagnostic program's actual output. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static char data[65536];
static void print(const char *str) {
    DWORD n; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),str,lstrlenA(str),&n,NULL);
}
static int has(const char *s) {
    for(const char *p=data;*p;p++) {
        const char *a=p,*b=s;
        while(*b && *a==*b) { a++; b++; }
        if(!*b) return 1;
    }
    return 0;
}
void entry(void) {
    HANDLE f=CreateFileW(L"X:\\meter.log",GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL);
    DWORD n=0;
    if(f==INVALID_HANDLE_VALUE || !ReadFile(f,data,sizeof(data)-1,&n,NULL)) ExitProcess(2);
    CloseHandle(f); data[n]=0;
    const char *checks[]={"cert=0","started=1 problem=0","BattC tag=1 capacity=7300 power=2",
        "Windows percent=73 AC=0","BattC tag=1 capacity=7400 power=5","Windows percent=74 AC=1",
        "valid=0","BattC tag=2 capacity=7500 power=5","Windows percent=75 AC=1","Y7BAT-VM-END"};
    unsigned missing=0;
    print("\r\nY700 battery integration results\r\n");
    for(unsigned i=0;i<sizeof(checks)/sizeof(checks[0]);i++) {
        if(has(checks[i])) print("PASS "); else { print("FAIL "); missing++; }
        print(checks[i]); print("\r\n");
    }
    print(missing?"FAIL\r\n":"ALL PASS\r\n");
    ExitProcess(missing);
}
