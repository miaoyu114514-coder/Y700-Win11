/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
static void print(ULONG step,ULONG result){
    char text[]="00 0x00000000\r\n";
    text[0]+=(char)(step/10);text[1]+=(char)(step%10);
    for(int i=0;i<8;i++)text[12-i]="0123456789ABCDEF"[(result>>(4*i))&15];
    DWORD done;WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),text,sizeof(text)-1,&done,NULL);
}
#define CHECK(n,f) do{HRESULT hr=(f);print(n,hr);if(FAILED(hr))ExitProcess(n);}while(0)
#ifdef AUX_NATIVE
// Short, non-musical 1 kHz channel identification pulse with 20 ms ramps.
// The kernel applies its own side mask, volume, hard ceiling and timeout.
int _fltused=0;
static const short cycle[48]={0,1253,2485,3674,4800,5844,6788,7616,8314,8869,9273,9518,9600,9518,9273,8869,8314,7616,6788,5844,4800,3674,2485,1253,0,-1253,-2485,-3674,-4800,-5844,-6788,-7616,-8314,-8869,-9273,-9518,-9600,-9518,-9273,-8869,-8314,-7616,-6788,-5844,-4800,-3674,-2485,-1253};
static void fill(BYTE *p,unsigned first,unsigned count,int side,int fp){
    for(unsigned i=0;i<count;i++){
        unsigned t=first+i;
        int v=0;
        if(t>=16800&&t<40800){
            unsigned scale=t-16800;
            if(scale>40800-t)scale=40800-t;
            if(scale>960)scale=960;
            v=cycle[t%48]*(int)scale/960;
        }
        for(int c=0;c<2;c++){
            int x=c==side?v:0;
            if(fp)((float*)p)[i*2+c]=x/32768.0f;
            else ((short*)p)[i*2+c]=(short)x;
        }
    }
}
#endif
void entry(void){
    CHECK(1,CoInitializeEx(NULL,COINIT_MULTITHREADED));
    IMMDeviceEnumerator *e=NULL;IMMDevice *d=NULL;IAudioClient *client=NULL;IAudioRenderClient *render=NULL;
    CHECK(2,CoCreateInstance(&CLSID_MMDeviceEnumerator,NULL,CLSCTX_ALL,&IID_IMMDeviceEnumerator,(void**)&e));
    CHECK(3,IMMDeviceEnumerator_GetDefaultAudioEndpoint(e,eRender,eConsole,&d));
    IPropertyStore *props=NULL;PROPVARIANT val={0};
    CHECK(4,IMMDevice_OpenPropertyStore(d,STGM_READ,&props));
    CHECK(5,IPropertyStore_GetValue(props,&PKEY_Device_FriendlyName,&val));
    if(val.vt!=VT_LPWSTR || !val.pwszVal || !wcsstr(val.pwszVal,L"Y700 TB322FU AW88461"))ExitProcess(50);
    CHECK(6,IMMDevice_Activate(d,&IID_IAudioClient,CLSCTX_ALL,NULL,(void**)&client));
    WAVEFORMATEX *fmt=NULL;CHECK(7,IAudioClient_GetMixFormat(client,&fmt));
    print(8,fmt->nSamplesPerSec);print(9,fmt->nChannels);
#ifdef AUX_NATIVE
    const WCHAR *cmd=GetCommandLineW();
    int side=wcsstr(cmd,L" /left")?0:wcsstr(cmd,L" /right")?1:-1;
    unsigned tag=fmt->wFormatTag;
    if(tag==WAVE_FORMAT_EXTENSIBLE&&fmt->cbSize>=22)tag=((WAVEFORMATEXTENSIBLE*)fmt)->SubFormat.Data1;
    int fp=tag==3&&fmt->wBitsPerSample==32;
    if(side>=0&&(fmt->nChannels!=2||fmt->nSamplesPerSec!=48000||
       !((fp&&fmt->nBlockAlign==8)||(tag==1&&fmt->wBitsPerSample==16&&fmt->nBlockAlign==4))))ExitProcess(53);
    print(22,tag);print(23,fmt->wBitsPerSample);
#endif
    CHECK(10,IAudioClient_Initialize(client,AUDCLNT_SHAREMODE_SHARED,0,3000000,0,fmt,NULL));
    UINT32 capacity;CHECK(11,IAudioClient_GetBufferSize(client,&capacity));print(12,capacity);
    CHECK(13,IAudioClient_GetService(client,&IID_IAudioRenderClient,(void**)&render));
    BYTE *data;CHECK(14,IAudioRenderClient_GetBuffer(render,capacity,&data));
    DWORD flags=AUDCLNT_BUFFERFLAGS_SILENT;
#ifdef AUX_NATIVE
    if(side>=0){flags=0;fill(data,0,capacity,side,fp);}
#endif
    CHECK(15,IAudioRenderClient_ReleaseBuffer(render,capacity,flags));
    CHECK(16,IAudioClient_Start(client));
    unsigned submitted=capacity;
    for(unsigned k=0;k<65;k++){
        Sleep(20);UINT32 padding=0;
        HRESULT rc=IAudioClient_GetCurrentPadding(client,&padding);
        if(FAILED(rc)||padding>capacity){print(17,rc);ExitProcess(17);}
        if(padding==capacity)continue;
        UINT32 n=capacity-padding;
        rc=IAudioRenderClient_GetBuffer(render,n,&data);if(FAILED(rc)){print(18,rc);ExitProcess(18);}
#ifdef AUX_NATIVE
        if(side>=0)fill(data,submitted,n,side,fp);
#endif
        rc=IAudioRenderClient_ReleaseBuffer(render,n,flags);if(FAILED(rc)){print(19,rc);ExitProcess(19);}
        submitted+=n;
    }
    print(20,submitted);CHECK(21,IAudioClient_Stop(client));
    IAudioRenderClient_Release(render);IAudioClient_Release(client);CoTaskMemFree(fmt);
    PropVariantClear(&val);IPropertyStore_Release(props);IMMDevice_Release(d);IMMDeviceEnumerator_Release(e);
    CoUninitialize();ExitProcess(submitted>=48000?0:52);
}
DEFINE_GUID(CLSID_MMDeviceEnumerator,0xbcde0395,0xe52f,0x467c,0x8e,0x3d,0xc4,0x57,0x92,0x91,0x69,0x2e);
DEFINE_GUID(IID_IMMDeviceEnumerator,0xa95664d2,0x9614,0x4f35,0xa7,0x46,0xde,0x8d,0xb6,0x36,0x17,0xe6);
DEFINE_GUID(IID_IAudioClient,0x1cb9ad4c,0xdbfa,0x4c32,0xb1,0x78,0xc2,0xf5,0x68,0xa7,0x03,0xb2);
DEFINE_GUID(IID_IAudioRenderClient,0xf294acfc,0x3146,0x4483,0xa7,0xbf,0xad,0xdc,0xa7,0xc2,0x60,0xe2);
