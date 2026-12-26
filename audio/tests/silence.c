/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Send exactly 1 s of digital silence to the Y700 endpoint only. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
static short zeros[48000*2];
static WAVEHDR hdr;
static WAVEOUTCAPSW caps;
static int target(void){
    UINT n=waveOutGetNumDevs();
    for(UINT i=0;i<n;i++){
        if(waveOutGetDevCapsW(i,&caps,sizeof(caps)))continue;
        for(int k=0;k<MAXPNAMELEN-4 && caps.szPname[k];k++)if(caps.szPname[k]=='Y'&&caps.szPname[k+1]=='7'&&caps.szPname[k+2]=='0'&&caps.szPname[k+3]=='0')return (int)i;
    }
    return -1;
}
void entry(void){
    int i=target();if(i<0)ExitProcess(101);
    HWAVEOUT h;WAVEFORMATEX fmt={WAVE_FORMAT_PCM,2,48000,192000,4,16,0};
    HANDLE e=CreateEventW(NULL,FALSE,FALSE,NULL);if(!e)ExitProcess(102);
    MMRESULT err=waveOutOpen(&h,i,&fmt,(DWORD_PTR)e,0,CALLBACK_EVENT);if(err)ExitProcess(200+err);
    hdr.lpData=(char*)zeros;hdr.dwBufferLength=sizeof(zeros);
    err=waveOutPrepareHeader(h,&hdr,sizeof(hdr));if(err)ExitProcess(300+err);
    ResetEvent(e);ULONGLONG start=GetTickCount64();
    err=waveOutWrite(h,&hdr,sizeof(hdr));if(err)ExitProcess(400+err);
    while(!(hdr.dwFlags&WHDR_DONE)&&GetTickCount64()-start<9000)WaitForSingleObject(e,100);
    int ok=!!(hdr.dwFlags&WHDR_DONE);waveOutReset(h);waveOutUnprepareHeader(h,&hdr,sizeof(hdr));waveOutClose(h);CloseHandle(e);
    ExitProcess(ok?0:501);
}
