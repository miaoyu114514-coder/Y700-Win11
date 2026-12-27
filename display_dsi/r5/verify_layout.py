"""Replay .401's own base and extension path selection offline, up to ZwOpenFile.
This simulator only maps user-supplied local images. Do not access the tablet."""
import sys,struct as s,hashlib,xml.etree.ElementTree as ET
from pathlib import Path,PureWindowsPath as Win
from link401 import ROOT,WORK,OUTPUT,ORIG,SOURCE,pefile,check,sha
from unicorn import Uc,UC_ARCH_ARM64,UC_MODE_ARM,UC_HOOK_CODE,UC_PROT_READ,UC_PROT_EXEC,UC_PROT_WRITE
from unicorn.arm64_const import UC_ARM64_REG_X0 as X0,UC_ARM64_REG_LR as LR,UC_ARM64_REG_PC as PC,UC_ARM64_REG_SP as SP
D=WORK.parent
KV='qcdx8750.inf_arm64_942a22ee4fb54de2'
EV='qcom_qcdxext.inf_arm64_c1939533930603f4'
NAME='qcdxkm8750.sys'
B='qcdxkmbase8750.bin'
E='qcdxkmext8750_piano.bin'
F=Win(r'\SystemRoot\System32\DriverStore\FileRepository')
S=Win(r'\SystemRoot\System32\drivers')
LIVE=F/KV/NAME
FAIL=S/'Y700DsiR5-13151'/NAME
FIX=S/'Y700DsiR5A'/KV/NAME
EXT=Win(r'C:\Windows\System32\DriverStore\FileRepository')/EV/E
B_HASH='bdc5d9669f3f76f938f9f64ba40af0a9ae69007b866126bd7534ec247f6943a2'
E_HASH='38f6f331db6d201cdbd7c8f9d5b389119052021c22c82a2948e27214cc64e51b'
K_HASH='f2777cf58930cd95109f0f2838b577d9d0068ee04571e11664bbcb5f8e8f79ca'
L_HASH='6e9a0513dc436bab4e20e8cf445aa09a5be68e6a2e4ca41a08c557bf017e757d'

def open_request(sysfile,module,kind):
    raw=sysfile.read_bytes()
    check(sha(raw) in (SOURCE,K_HASH),'unrecognized .401 image')
    pe=pefile.PE(data=raw,fast_load=True)
    pe.parse_data_directories(directories=[1])
    u=Uc(UC_ARCH_ARM64,UC_MODE_ARM)
    base=pe.OPTIONAL_HEADER.ImageBase
    u.mem_map(base,pe.OPTIONAL_HEADER.SizeOfImage)
    for sec in pe.sections:
        u.mem_write(base+sec.VirtualAddress,sec.get_data())
    u.mem_protect(base,pe.OPTIONAL_HEADER.SizeOfImage,UC_PROT_READ|UC_PROT_EXEC)
    heap=0x400000
    imports=0x500000
    u.mem_map(heap,0x30000,UC_PROT_WRITE|UC_PROT_READ)
    u.mem_map(imports,0x1000,UC_PROT_READ|UC_PROT_EXEC)
    api={}
    for t in pe.DIRECTORY_ENTRY_IMPORT:
        for imp in t.imports:
            a=imports+4*len(api)
            api[a]=imp.name.decode()
            u.mem_write(imp.address,s.pack('<Q',a))
    opened=[]
    def q(a):return s.unpack('<Q',u.mem_read(a,8))[0]
    def wide(a):
        d=u.mem_read(a,768)
        for pos in range(0,len(d),2):
            if d[pos:pos+2]==b'\0\0':return d[:pos].decode('utf-16le')
        raise ValueError('bad wide string')
    def setus(a,b):
        n=len(wide(b).encode('utf-16le'))
        u.mem_write(a,s.pack('<HH4xQ',n,n+2,b))
    def string(a,t):
        u.mem_write(a,str(t).encode('utf-16le')+b'\0\0')
    def callback(u,pc,sz,_):
        nonlocal heap
        a,b,c,d,e,f=[u.reg_read(X0+i) for i in range(6)]
        rc=0
        if pc==base+0x55e248:
            check(wide(c)==('AcpiExtFile' if kind else 'AcpiBaseFile'),'wrong registry selector')
            string(0x420000,EXT if kind else B)
            u.mem_write(e,s.pack('<Q',0x420000))
        else:
            name=api[pc]
            if name=='IoQueryFullDriverPath':
                string(0x421000,module)
                setus(b,0x421000)
            elif name=='RtlInitUnicodeString':setus(a,b)
            elif name=='KeGetCurrentIrql':rc=0
            elif name=='ExAllocatePool2':
                check(0<b<2048,'pool request')
                rc=heap
                heap+=4096
            elif name=='ExFreePoolWithTag':pass
            elif name=='ZwOpenFile':
                us=q(c+16)
                n=s.unpack('<H',u.mem_read(us,2))[0]
                path=wide(q(us+8))
                check(n==2*len(path) and d and e==1 and f==0x20,'object attributes')
                opened.append(Win(path))
                u.emu_stop()
                return
            else:raise ValueError(name)
        u.reg_write(X0,rc)
        u.reg_write(PC,u.reg_read(LR))
    u.hook_add(UC_HOOK_CODE,callback,begin=imports,end=imports+4095)
    u.hook_add(UC_HOOK_CODE,callback,begin=base+0x55e248,end=base+0x55e248)
    u.reg_write(SP,0x42f000)
    u.reg_write(X0,0x410000)
    u.reg_write(X0+1,kind)
    u.emu_start(base+0x6385b8,base+0x638a38,count=30000)
    check(len(opened)==1,'expected one file open')
    return opened[0]

def observed():
    if not (D/'DxgKrnl-456.xml').is_file():
        print('Using the documented r5 missing extension path (no local event log)')
        return S/EV/E
    doc=ET.parse(D/'DxgKrnl-456.xml')
    event=doc.find('.//{*}EventID')
    fields={i.attrib['Name']:i.text for i in doc.findall('.//{*}Data')}
    check(event.text=='456' and fields['BucketingString']=='AcpiBinaryExtensionLoad'
          and fields['Status']=='3221225473','wrong event')
    return Win(fields['DescriptionString'])

def replay():
    wanted=observed()
    for f,k,exp in ((ORIG,LIVE,F/EV/E),(OUTPUT,FAIL,wanted),(OUTPUT,FIX,FIX.parents[1]/EV/E)):
        b,e=[open_request(f,k,i) for i in (0,1)]
        print(f'KMD {k}\n    base {b}\n    ext  {e}')
        check(b==k.parent/B and e==exp,'unexpected path')
    check(wanted==S/EV/E and wanted!=F/EV/E,'missing file in old layout')
    print('Verified the r5 failure path and both r5A runtime paths.')
if __name__=='__main__':replay()
