$ErrorActionPreference = 'Stop'
# Strictly READ-ONLY extraction of FAT16/FAT32 files from LUN 4 bluetooth_a (LBA 94470, 8 MiB, 4096-byte sectors)
# NEVER modifies disk online/readonly attributes or writes a single byte to PhysicalDrive4!
$offset = [int64]94470 * 4096
$size   = 8 * 1024 * 1024
$outImg = 'C:\Y700Bt\bluetooth_a.img'
New-Item -ItemType Directory -Force -Path 'C:\Y700Bt\fw' | Out-Null

Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class RawRead {
    [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
    static extern SafeFileHandle CreateFile(string name, uint access, uint share, IntPtr sec, uint disp, uint flags, IntPtr tmpl);
    public static void CopySlice(string dev, long offset, int count, string dst) {
        using (var h = CreateFile(dev, 0x80000000u, 3u, IntPtr.Zero, 3u, 0u, IntPtr.Zero)) {
            if (h.IsInvalid) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            using (var fs = new FileStream(h, FileAccess.Read))
            using (var os = new FileStream(dst, FileMode.Create, FileAccess.Write)) {
                fs.Seek(offset, SeekOrigin.Begin);
                byte[] buf = new byte[65536];
                int rem = count;
                while (rem > 0) {
                    int n = fs.Read(buf, 0, Math.Min(buf.Length, rem));
                    if (n <= 0) break;
                    os.Write(buf, 0, n);
                    rem -= n;
                }
            }
        }
    }
}
"@

[RawRead]::CopySlice('\\.\PhysicalDrive4', $offset, $size, $outImg)
Write-Host "Extracted $outImg ($((Get-Item $outImg).Length) bytes)"
# Verify FAT signature
$hdr = [System.IO.File]::ReadAllBytes($outImg)
$sig = "{0:X2}{1:X2}" -f $hdr[510], $hdr[511]
$oem = [System.Text.Encoding]::ASCII.GetString($hdr, 3, 8)
Write-Host "FAT boot signature: 0x$sig OEM='$oem'"
