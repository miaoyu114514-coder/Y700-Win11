"""Offline ARM64 event service replay with explicit pull-activation semantics.
Replay the signed helper and KMD, including negative cases in the service.
PowerShell proof records may only touch Test* diagnostics.
"""
import sys
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'r5'))
from test_epoch import *
from audit import image_guard
BUILD=WORK.parent.parent/'r5a/epoch2'
EXE=BUILD/'Y700R5Epoch.exe'

class PullService(Service):
    def __init__(self,p,scenario):
        super().__init__(p,scenario)
        self.v={}
        self.activated=False
        self.last_error=0
        self.testsub=False
        self.testready=False
        self.pending=False
        self.count=0
        self.qpc_calls=0
        self.inputs=[]
        self.created=0
        self.waited=0
    def run(self,start):
        if start!=SV+0x1000:
            proof=self.scenario.startswith('proof')
            self.u.reg_write(X[0],2 if proof else 1)
            self.u.reg_write(X[1],STACK+0x200)
            self.u.mem_write(STACK+0x200,pq(STACK+0x240)+pq(STACK+0x280))
            self.u.mem_write(STACK+0x240,('Y700R5Epoch\0').encode('utf-16le'))
            self.u.mem_write(STACK+0x280,('VerifyOnce\0').encode('utf-16le'))
        super().run(start)
    def call(self,name,x):
        u=self.u
        a,b,c,d,e,f,g,h,i=x[:9]
        if name=='RegDeleteValueW':
            key=char16(u,b)
            assert key in ('Enter506','StartedQpc','Version','PrimedQpc','LastResult','TestCount','TestFirst','TestSecond','TestClosed')
            return 0
        if name=='RegSetValueExW':
            key=char16(u,b)
            if key!='Enter506':
                assert d in (4,11) and f==(8 if d==11 else 4)
                self.v[key]=int.from_bytes(u.mem_read(e,f),'little')
                if key=='StartedQpc':assert self.activated and self.v['Version']==2 and self.v['PrimedQpc']>0
                if key=='LastResult':self.result=self.v[key]
                return 0
        if name=='QueryPerformanceCounter':
            self.qpc_calls+=1
            val=self.qpc if self.delivered else (100+self.qpc_calls)*HZ
            u.mem_write(a,pq(val));return 1
        if name=='CreateEventW':
            self.created+=1
            if self.created==3:
                self.active.add(0xb1)
                return 0xb1
        if name=='EvtSubscribe' and b==0xb1:
            assert self.scenario.startswith('proof') and char16(u,c)=='Windows PowerShell'
            assert char16(u,d)=="*[System[Provider[@Name='PowerShell'] and EventID=400]]"
            assert h==1
            self.active.add(0xb2)
            self.testsub=True
            return 0xb2
        if name=='ResetEvent':assert a in (0x81,0xb1);return 1
        if name=='GetLastError':
            if self.last_error:
                rc=self.last_error
                self.last_error=0
                return rc
            return 5
        if name=='WaitForMultipleObjects':
            assert self.activated and c==0
            self.waited+=1
            if self.testsub:
                assert self.testready and a==3 and 0<d<=45000
                if self.count>=2:raise ValueError('test not closed')
                self.pending=True
                return 2
            assert a==2 and (d&0xffffffff)==0xffffffff
            if self.scenario=='proof' or self.done:return 0
            self.pending=True
            return 1
        if name=='EvtNext':
            assert b==1 and d==200 and e==0
            if not self.pending:
                if a==0xb2:self.testready=True
                elif a==0xc2:
                    if self.scenario=='timeout':
                        self.last_error=1460
                        return 0
                    self.activated=True
                    if self.delivered:self.done=True
                else:raise ValueError('wrong channel')
                self.last_error=259
                return 0
            self.pending=False
            if a==0xb2:
                assert self.testready
                self.active.add(0xb3)
                self.count+=1
                u.mem_write(c,pq(0xb3))
            else:
                assert a==0xc2 and self.activated
                self.active.add(0xc3)
                self.delivered=True
                u.mem_write(c,pq(0xc3))
            u.mem_write(f,p32(1))
            return 1
        if name=='EvtRender' and b==0xb3:
            u.mem_write(e+2*16,st.pack('<QII',400,1,6))
            u.mem_write(e+9*16,st.pack('<QII',17000+self.count,1,10))
            u.mem_write(f,p32(528));u.mem_write(g,p32(18))
            return 1
        if name=='EvtClose' and a==0xb2:self.testsub=False
        return super().call(name,x)

    def verify(self,p):
        self.run(SV+p.OPTIONAL_HEADER.AddressOfEntryPoint)
        self.run(self.main)
        assert not self.active
        if self.scenario in ('frequency','denied','nosub','timeout'):
            assert [r[1] for r in self.status]==[2,1] and self.status[-1][3]!=0
        else:
            assert [r[1] for r in self.status]==[2,4,1] and self.status[-1][3]==0
            assert self.activated and self.waited and self.v['PrimedQpc']>=self.v['StartedQpc']>0
            if self.scenario.startswith('proof'):
                assert [self.v[k] for k in ('TestCount','TestFirst','TestSecond','TestClosed')]==[2,17001,17002,1]
                if self.scenario=='proof':assert self.result is None
        assert len(self.history)==int(self.scenario in ('valid','proof_then_power'))

def check_all():
    p=pefile.PE(str(EXE))
    if '--signed' in sys.argv:image_guard(pefile.PE(data=EXE.read_bytes()))
    check({d.dll.lower() for d in p.DIRECTORY_ENTRY_IMPORT}=={b'kernel32.dll',b'advapi32.dll',b'wevtapi.dll'},'import libraries')
    old=pefile.PE(str(WORK/'Y700R5Epoch.exe'))
    api=lambda pe:{(d.dll.lower(),f.name) for d in pe.DIRECTORY_ENTRY_IMPORT for f in d.imports}
    check(api(p)==api(old),'unexpected import change')
    pe=pefile.PE(str(OUTPUT),fast_load=True)
    pe.parse_data_directories(directories=[1])
    r=Rig(pe,0x140000000)
    for case in ('valid','proof','proof_then_power','future','stale','guid','exit','pid','type','frequency','denied','nosub','timeout'):
        service=PullService(p,case)
        service.verify(p)
        r.reset();r.arm()
        r.marker=service.history[0] if service.history else None
        r.invoke(ON)
        if case in ('valid','proof_then_power'):r.normal()
        else:assert not r.edges
        print(case,'receipts',len(service.history),'edges',len(r.edges))
    print('PASS 13 cases using simulated events. No device access.')
if __name__=='__main__':check_all()
