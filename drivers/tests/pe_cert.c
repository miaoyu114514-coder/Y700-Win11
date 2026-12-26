/* VM test only. Never packaged. Restricted to a freshly booted PE RAM disk. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
static BYTE bytes[8192];
void entry(void) {
    HKEY k=NULL;
    if(RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SYSTEM\\CurrentControlSet\\Control\\MiniNT",0,KEY_READ,&k)!=ERROR_SUCCESS) ExitProcess(5);
    RegCloseKey(k);
    HANDLE f=CreateFileW(L"X:\\Y7VM\\Y700-Test.cer",GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,0);
    if(f==INVALID_HANDLE_VALUE) ExitProcess(10);
    DWORD n=0; if(!ReadFile(f,bytes,sizeof(bytes),&n,NULL)) ExitProcess(11);
    CloseHandle(f);
    for(int i=0;i<2;i++) {
        HCERTSTORE store=CertOpenStore(CERT_STORE_PROV_SYSTEM_W,0,0,CERT_SYSTEM_STORE_LOCAL_MACHINE,i?L"TrustedPublisher":L"ROOT");
        if(!store) ExitProcess(12);
        if(!CertAddEncodedCertificateToStore(store,X509_ASN_ENCODING,bytes,n,CERT_STORE_ADD_REPLACE_EXISTING,NULL)) ExitProcess(13);
        CertCloseStore(store,0);
    }
    ExitProcess(0);
}
