// SPDX-License-Identifier: BSD-2-Clause-Patent
// Used from Windows PowerShell on the tablet. No private driver commands.
using System;
using System.Runtime.InteropServices;
using System.IO;
namespace Y700 {
[ComImport,Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")]
class Enumerator {}
[ComImport,Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface Devices {
    void EnumAudioEndpoints(int flow,int flags,out IntPtr list);
    void GetDefaultAudioEndpoint(int flow,int role,out Device device);
}
[ComImport,Guid("D666063F-1587-4E43-81F1-B948E807363F"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface Device {
    void Activate(ref Guid id,int ctx,IntPtr args,[MarshalAs(UnmanagedType.IUnknown)] out object api);
    void OpenPropertyStore(int mode,out IntPtr props);
    void GetId([MarshalAs(UnmanagedType.LPWStr)] out string id);
}
[ComImport,Guid("5CDF2C82-841E-4546-9722-0CF74078229A"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface Volume {
    void RegisterControlChangeNotify(IntPtr p);
    void UnregisterControlChangeNotify(IntPtr p);
    void GetChannelCount(out uint count);
    void SetMasterVolumeLevel(float db,IntPtr ctx);
    void SetMasterVolumeLevelScalar(float value,IntPtr ctx);
    void GetMasterVolumeLevel(out float db);
    void GetMasterVolumeLevelScalar(out float value);
    void SetChannelVolumeLevel(uint side,float db,IntPtr ctx);
    void SetChannelVolumeLevelScalar(uint side,float value,IntPtr ctx);
    void GetChannelVolumeLevel(uint side,out float db);
    void GetChannelVolumeLevelScalar(uint side,out float value);
    void SetMute([MarshalAs(UnmanagedType.Bool)] bool value,IntPtr ctx);
    void GetMute([MarshalAs(UnmanagedType.Bool)] out bool value);
}
public sealed class Endpoint {
    readonly Volume api;
    readonly float left,right;
    readonly bool muted;
    public Endpoint(string instance){
        Devices enumerator=(Devices)new Enumerator();
        Device d;enumerator.GetDefaultAudioEndpoint(0,1,out d);
        string id;d.GetId(out id);
        if(!String.Equals(instance,@"SWD\MMDEVAPI\"+id,StringComparison.OrdinalIgnoreCase))
            throw new InvalidOperationException("Unexpected default audio endpoint");
        object obj;Guid iid=typeof(Volume).GUID;
        d.Activate(ref iid,23,IntPtr.Zero,out obj);
        api=(Volume)obj;
        uint channels;api.GetChannelCount(out channels);
        if(channels!=2)throw new InvalidOperationException("Expected stereo endpoint");
        left=Level(0);right=Level(1);muted=Muted();
    }
    public float Level(uint side){float db;api.GetChannelVolumeLevel(side,out db);return db;}
    public bool Muted(){bool m;api.GetMute(out m);return m;}
    public string Status(){
        float s;api.GetMasterVolumeLevelScalar(out s);
        return String.Format("L={0}dB R={1}dB value={2:F3} mute={3}",Level(0),Level(1),s,Muted());
    }
    public void Low(int db,bool mute){
        if(db< -42||db> -18)throw new ArgumentOutOfRangeException("db");
        if(mute)api.SetMute(true,IntPtr.Zero);
        api.SetMasterVolumeLevel(db,IntPtr.Zero);
        if(Math.Abs(Level(0)-db)>0.51||Math.Abs(Level(1)-db)>0.51)
            throw new InvalidOperationException("Unexpected volume");
        if(!mute)api.SetMute(false,IntPtr.Zero);
        if(Muted()!=mute)throw new InvalidOperationException("Mute state mismatch");
    }
    public void Restore(){
        api.SetMute(true,IntPtr.Zero);
        api.SetChannelVolumeLevel(0,left,IntPtr.Zero);
        api.SetChannelVolumeLevel(1,right,IntPtr.Zero);
        api.SetMute(muted,IntPtr.Zero);
        if(Math.Abs(Level(0)-left)>0.01||Math.Abs(Level(1)-right)>0.01||Muted()!=muted)
            throw new InvalidOperationException("Check original levels");
    }
    // Deterministic, quiet filtered noise for ordinary WinMM playback.
    // Both sides carry signal throughout a loop. Endpoints fade to zero.
    public static MemoryStream Noise(int ms){
        if(ms<100||ms>4000)throw new ArgumentOutOfRangeException("ms");
        MemoryStream m=new MemoryStream();
        BinaryWriter w=new BinaryWriter(m);
        int frames=ms*48;
        w.Write(0x46464952);w.Write(36+frames*4);w.Write(0x45564157);
        w.Write(0x20746D66);w.Write(16);w.Write(0x00020001);w.Write(48000);w.Write(192000);w.Write(0x00100004);
        w.Write(0x61746164);w.Write(frames*4);
        Random r=new Random(8750);
        int[] z=new int[2];
        for(int i=0;i<frames;i++){
            int ramp=Math.Min(480,Math.Min(i,frames-1-i));
            for(int c=0;c<2;c++){
                z[c]=(z[c]*3+r.Next(-7200,7201))/4;
                w.Write((short)(z[c]*ramp/480));
            }
        }
        w.Flush();m.Position=0;return m;
    }
}
}
