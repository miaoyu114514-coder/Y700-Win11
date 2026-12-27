"""Offline execution of the linked LocalService binary and .401 together."""
from replay import *
import uuid

SV=0x140000000
EXIT=API_BASE+0xe00
GUID=uuid.UUID('331c3b3a-2005-44c2-ac5e-77220c37d6b4').bytes_le
QUERY="*[System[Provider[@Name='Microsoft-Windows-Kernel-Power'] and EventID=506]]"
FT=134427556132251818
OFF_TIME=48332526000

class Service:
    def __init__(self,pe,scenario):
        self.u=u=Uc(UC_ARCH_ARM64,UC_MODE_ARM)
        self.scenario=scenario
        self.qpc=OFF_TIME-31*MS+27*MS
        self.clock=FT+27*10000
        self.active=set()
        self.history=[]
        self.status=[]
        self.result=None
        self.calls=0
        self.delivered=False
        self.done=False
        self.api={}
        u.mem_map(SV,pe.OPTIONAL_HEADER.SizeOfImage)
        for s in pe.sections:
            u.mem_write(SV+s.VirtualAddress,s.get_data())
            u.mem_protect(SV+s.VirtualAddress,align(s.Misc_VirtualSize,4096),s.Characteristics>>29&1 and 5 or
                          (3 if s.Characteristics&0x80000000 else 1))
        u.mem_map(STACK,0x4000,UC_PROT_READ|UC_PROT_WRITE)
        u.mem_map(API_BASE,4096,UC_PROT_READ|UC_PROT_EXEC)
        for dll in pe.DIRECTORY_ENTRY_IMPORT:
            for i in dll.imports:
                a=API_BASE+4*len(self.api)
                self.api[a]=i.name.decode()
                u.mem_write(i.address,pq(a))
        u.hook_add(UC_HOOK_CODE,self.stub,begin=API_BASE,end=API_BASE+0xdff)
    def stub(self,u,pc,sz,_):
        x=[u.reg_read(k) for k in X[:8]]
        x.extend(st.unpack('<QQ',u.mem_read(u.reg_read(SP),16)))
        ret=self.call(self.api[pc],x)
        for k in X[1:18]:u.reg_write(k,0x204040)
        u.reg_write(X[0],0 if ret is None else ret)
        u.reg_write(PC,u.reg_read(X[30]))
    def call(self,name,x):
        self.calls+=1
        u=self.u
        a,b,c,d,e,f,g,h,i=x[:9]
        t=self.scenario
        if name=='StartServiceCtrlDispatcherW':
            p,self.main,z,w=st.unpack('<QQQQ',u.mem_read(a,32))
            assert char16(u,p)=='Y700R5Epoch' and z==w==0
            return 1
        if name=='ExitProcess':
            assert a==0
            u.reg_write(X[30],EXIT)
            return
        if name=='RegisterServiceCtrlHandlerExW':
            assert char16(u,a)=='Y700R5Epoch' and b and not c
            return 0xc5
        if name=='SetServiceStatus':
            assert a==0xc5
            status=st.unpack('<7I',u.mem_read(b,28))
            assert status[0]==0x10 and status[2] in (0,5)
            self.status.append(status)
            return 1
        if name=='QueryPerformanceFrequency':u.mem_write(a,pq(10000000 if t=='frequency' else HZ));return 1
        if name=='QueryPerformanceCounter':u.mem_write(a,pq(self.qpc if self.delivered else 101*HZ));return 1
        if name=='GetSystemTimePreciseAsFileTime':
            u.mem_write(a,pq(FT-100 if t=='future' else FT+100000001 if t=='stale' else self.clock))
            return
        if name=='CreateEventW':
            assert not a and b==1 and c==0 and d==0
            handle=0x80+len(self.active)
            self.active.add(handle)
            return handle
        if name=='EvtCreateRenderContext':
            assert (a,b,c)==(0,0,1)
            self.active.add(0xc0)
            return 0xc0
        if name=='RegCreateKeyExW':
            assert (a&0xffffffff)==0x80000002 and char16(u,b)==KEY.split('Machine\\')[1]
            assert c==0 and d==0 and e==1 and f==2 and g==0 and i==0
            if t=='denied':return 5
            u.mem_write(h,pq(0xc1))
            self.active.add(0xc1)
            return 0
        if name=='RegDeleteValueW':
            assert a==0xc1 and char16(u,b) in ('Enter506','StartedQpc')
            return 0
        if name=='RegSetValueExW':
            assert a==0xc1 and not c
            key=char16(u,b)
            if key=='StartedQpc':
                assert d==11 and f==8
            elif key=='Enter506':
                assert d==3 and f==40
                self.history.append(bytes(u.mem_read(e,f)))
            else:
                assert key=='LastResult' and d==4 and f==4
                self.result=get32(u.mem_read(e,4),0)
            return 0
        if name=='EvtSubscribe':
            assert not a and b==0x81 and char16(u,c)=='System' and char16(u,d)==QUERY
            assert e==f==g==0 and h==1
            if t=='nosub':return 0
            self.active.add(0xc2)
            return 0xc2
        if name=='WaitForMultipleObjects':
            assert a==2 and st.unpack('<QQ',u.mem_read(b,16))==(0x80,0x81)
            assert c==0 and (d&0xffffffff)==0xffffffff
            return 0 if self.done else 1
        if name=='ResetEvent':assert a==0x81;return 1
        if name=='EvtNext':
            assert (a,b,d,e)==(0xc2,1,0,0)
            if self.delivered:
                self.done=True
                return 0
            self.delivered=True
            u.mem_write(c,pq(0xc3));u.mem_write(f,p32(1))
            self.active.add(0xc3)
            return 1
        if name=='GetLastError':return 259 if self.done else 5
        if name=='EvtRender':
            assert (a,b,c,d)==(0xc0,0xc3,0,4096)
            def variant(index,val,kind):u.mem_write(e+16*index,st.pack('<QII',val,1,kind))
            u.mem_write(e+512,bytes(16) if t=='guid' else GUID)
            variant(1,e+512,15)
            variant(2,507 if t=='exit' else 506,6)
            variant(8,FT,17)
            variant(9,13127,10)
            variant(12,400 if t=='pid' else 4,6 if t=='type' else 8)
            u.mem_write(f,p32(528))
            u.mem_write(g,p32(18))
            return 1
        if name in ('EvtClose','CloseHandle','RegCloseKey'):
            self.active.remove(a)
            return 1 if name!='RegCloseKey' else 0
        raise AssertionError(name)

    def run(self,start):
        u=self.u
        u.reg_write(X[30],EXIT)
        u.reg_write(SP,STACK+0x3ff0)
        u.emu_start(start,EXIT,count=4000)
        assert u.reg_read(PC)==EXIT
    def check(self,p):
        self.run(SV+p.OPTIONAL_HEADER.AddressOfEntryPoint)
        self.run(self.main)
        assert not self.active
        if self.scenario in ('frequency','denied','nosub'):
            assert [r[1] for r in self.status]==[2,1] and self.status[-1][3]!=0
        else:
            assert [r[1] for r in self.status]==[2,4,1] and self.status[-1][3]==0
            assert (self.result==0)==(self.scenario=='valid')
        assert len(self.history)==int(self.scenario=='valid')

def test():
    exe=pefile.PE(str(WORK/'Y700R5Epoch.exe'))
    pe=pefile.PE(str(OUTPUT),fast_load=True)
    pe.parse_data_directories(directories=[1])
    r=Rig(pe,0x73210000)
    for scenario in ('valid','future','stale','guid','exit','pid','type','frequency','denied','nosub'):
        s=Service(exe,scenario)
        s.check(exe)
        r.reset()
        r.arm()
        r.marker=s.history[0] if s.history else None
        r.invoke(ON)
        if scenario=='valid':
            assert st.unpack('<IIqqqq',r.marker)==(ONCE,4,13127,OFF_TIME-31*MS,s.qpc,FT)
            r.normal()
        else:
            assert not r.edges
        print(f'epoch {scenario}: OK, {s.calls} API calls, {len(r.edges)} transitions')
if __name__=='__main__':test()
