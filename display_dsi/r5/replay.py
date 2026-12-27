"""Execute the actual linked .401 ARM64 panel paths on a host, with synthetic
GPIO, timer, registry, and vendor transfer endpoints. No device access."""
from link401 import *
from unicorn import (Uc,UC_ARCH_ARM64,UC_MODE_ARM,UC_HOOK_CODE,UC_HOOK_MEM_WRITE,
                      UC_HOOK_MEM_READ,UC_PROT_READ,UC_PROT_WRITE,UC_PROT_EXEC)
import unicorn.arm64_const as reg

X=[getattr(reg,'UC_ARM64_REG_X'+str(i)) for i in range(31)]
SP,PC=reg.UC_ARM64_REG_SP,reg.UC_ARM64_REG_PC
STACK,CTX,MM,API_BASE=0x2000000,0x3000000,0x4000000,0x5000000
HZ,MS=19200000,19200
KEY='\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\Y700R5Epoch\\Parameters\\Session'
TIMER=0x100010
K=0x81234567
pins=[161,72,73,98]
OFF,ON=CALLS
ONCE=0x35010506
def pq(x):return st.pack('<Q',x)
def p32(x):return st.pack('<I',x)
def signed(x):return x if x<(1<<63) else x-(1<<64)
def char16(u,a):
    b=u.mem_read(a,512)
    for i in range(0,len(b),2):
        if b[i:i+2]==b'\0\0':return b[:i].decode('utf-16le')
    raise AssertionError('no terminator')

class Rig:
    def __init__(self,image,base):
        self.base=base
        self.u=u=Uc(UC_ARCH_ARM64,UC_MODE_ARM)
        u.mem_map(base,0x722000)
        for s in image.sections:
            a=base+s.VirtualAddress
            u.mem_write(a,s.get_data())
        u.mem_protect(base,0x722000,UC_PROT_READ)
        for s in image.sections:
            if s.Characteristics&0x20000000:
                u.mem_protect(base+s.VirtualAddress,align(s.Misc_VirtualSize,4096),UC_PROT_READ|UC_PROT_EXEC)
        u.mem_protect(base+STATE,4096,UC_PROT_READ|UC_PROT_WRITE)
        u.mem_map(STACK,0x4000,UC_PROT_READ|UC_PROT_WRITE)
        u.mem_map(CTX,4096,UC_PROT_READ)
        u.mem_map(MM,4096*4,UC_PROT_READ)
        u.mem_protect(MM+3*4096,4096,UC_PROT_READ|UC_PROT_WRITE)
        u.mem_map(API_BASE,4096,UC_PROT_EXEC|UC_PROT_READ)
        self.api={}
        for table in image.DIRECTORY_ENTRY_IMPORT:
            for i in table.imports:
                if i.name and i.name.decode() in API:
                    address=API_BASE+4*len(self.api)
                    self.api[address]=i.name.decode()
                    u.mem_write(base+i.address-image.OPTIONAL_HEADER.ImageBase,pq(address))
        u.mem_write(base+COOKIE,pq(0x8f3201c12211))
        u.hook_add(UC_HOOK_CODE,self.call,begin=API_BASE,end=API_BASE+4095)
        u.hook_add(UC_HOOK_CODE,self.call,begin=base+BIND['Send401'],end=base+BIND['Send401'])
        u.hook_add(UC_HOOK_MEM_WRITE,self.write)
        u.hook_add(UC_HOOK_MEM_READ,self.read,begin=MM,end=MM+16383)
        self.calls=0
        self.reset()

    def reset(self):
        self.u.mem_write(self.base+STATE,bytes(4096))
        self.rc=self.irql=0
        self.now=48332526000
        self.hz=HZ
        self.marker=None
        self.fault=''
        self.maps={}
        self.mapping=[]
        self.edges=[]
        self.timers=[]
        self.logs=[]
        self.handle=self.timer=self.armed=False
        self.events=[]
        self.sends=[]
        self.setconfig()
        for i,pin in enumerate(pins):
            self.u.mem_write(MM+4096*i,st.pack('<II',0x3c0 if pin==98 else 0x3c3,3))
    def setconfig(self,width=1904,height=3040,links=2,dsc=1,second=1,seq=1):
        u=self.u
        for num in (0,1):
            a=self.cfg(num)
            u.mem_write(a+0x34,st.pack('<II',width,height))
            u.mem_write(a+0x22ac,p32(dsc))
            u.mem_write(a+0x5a8,pq(seq))
            u.mem_write(self.base+BIND['Links401']+num*8,pq(CTX))
        u.mem_write(CTX+0xbc,p32(links))
        u.mem_write(CTX+0x18,pq(0x98765432)+pq(second))
    def cfg(self,n):return self.base+BIND['Config401']+n*0x4808
    def q(self,a):return st.unpack('<Q',self.u.mem_read(a,8))[0]
    def io(self):return get32(self.u.mem_read(MM+3*4096+4,4),0)
    def us(self,at):
        n,cap,p=st.unpack('<HH4xQ',self.u.mem_read(at,16))
        assert n+2==cap
        return self.u.mem_read(p,n).decode('utf-16le')
    def write(self,u,_,a,size,v,__):
        if STACK<=a and a+size<=STACK+0x4000:return
        if self.base+STATE<=a and a+size<=self.base+STATE+32:return
        assert a==MM+3*4096+4 and size==4 and MM+3*4096 in self.maps,(hex(a),size)
        old=self.io()
        assert v^old in (0,2) and v<4
        self.edges.append(((v>>1)&1,self.now))
    def read(self,u,_,a,size,v,__):
        assert (a&-4096) in self.maps and a%4096 in (0,4) and size==4
    def call(self,u,pc,sz,_):
        x=[u.reg_read(i) for i in X[:8]]
        assert u.reg_read(SP)%16==0
        if pc==self.base+BIND['Send401']:
            assert not self.timer and not self.handle and not self.maps
            assert x[:4]==self.expect,('ABI',x[:4],self.expect)
            self.sends.append((x[:4],self.now))
            out=self.rc
        else:
            fn=self.api[pc]
            self.events.append(fn)
            out=self.kernel(fn,x)
        for i in range(1,18):u.reg_write(X[i],0xdead4000+i)
        u.reg_write(X[0],out or 0)
        u.reg_write(PC,u.reg_read(X[30]))
    def kernel(self,name,x):
        u=self.u
        a,b,c,d,e=x[:5]
        if name=='KeGetCurrentIrql':return self.irql
        if name=='DbgPrintEx':
            assert b==0
            self.logs.append(bytes(u.mem_read(c,120)).split(b'\0')[0].decode())
            return 0
        if name=='KeQueryPerformanceCounter':
            if a:u.mem_write(a,pq(self.hz))
            return self.now
        if name=='RtlInitUnicodeString':
            s=char16(u,b)
            assert s in (KEY,'Enter506')
            u.mem_write(a,st.pack('<HH4xQ',len(s)*2,len(s)*2+2,b))
            return
        if name=='ZwOpenKey':
            assert b==1 and self.us(self.q(c+16))==KEY and get32(u.mem_read(c+24,4),0)==0x240
            if self.fault=='no-key':return 0xc0000034
            self.handle=True
            u.mem_write(a,pq(K))
            return 0
        if name=='ZwQueryValueKey':
            assert self.handle and a==K and self.us(b)=='Enter506' and c==2 and e==52
            if not self.marker:return 0xc0000034
            size=39 if self.fault=='length' else 40
            u.mem_write(d,st.pack('<III',0,1 if self.fault=='type' else 3,size)+self.marker)
            u.mem_write(x[5],p32(52 if self.fault!='truncated' else 51))
            return 0
        if name=='ZwClose':
            assert a==K and self.handle
            self.handle=False
            return 0
        if name=='MmMapIoSpaceEx':
            assert not self.handle and self.irql==0
            pin=(a-0xf100000)//4096
            assert a==0xf100000+pin*4096 and pin in pins and b==8 and c==(0x204 if pin==98 else 0x202)
            self.mapping.append(pin)
            if self.fault==f'map{pin}':return 0
            p=MM+pins.index(pin)*4096
            assert p not in self.maps
            self.maps[p]=pin
            return p
        if name=='MmUnmapIoSpace':
            assert b==8
            del self.maps[a]
            return
        if name=='ExAllocateTimer':
            assert not self.timer and not a and not b and c==4
            if self.fault=='timer':return 0
            self.timer=True
            return TIMER
        if name=='ExSetTimer':
            assert self.timer and a==TIMER and not c and not d and not self.armed
            self.armed=True
            self.timers.append(-signed(b))
            return 0
        if name=='KeWaitForSingleObject':
            assert (a,b,c,d)==(TIMER,0,0,0) and signed(self.q(e))==-500000 and self.armed
            self.armed=False
            i=len(self.timers)
            if self.fault==f'timeout{i}':
                self.now+=50*MS
                return 0x102
            self.now+=self.timers[-1]*192//100
            if self.fault==f'early{i}':self.now-=2
            if self.fault==f'late{i}':self.now+=60*MS
            if self.fault==f'drift{i}':u.mem_write(MM+3*4096+4,p32(self.io()^1))
            return 0
        if name=='ExDeleteTimer':
            assert (a,b,c,d)==(TIMER,1,1,0) and self.timer and not self.armed
            self.timer=False
            return
        if name=='KeStallExecutionProcessor':
            assert a==4
            self.now+=77
            high=self.io()&2
            val=high|(high>>1)
            if self.fault==f'latch{len(self.edges)}':val^=1
            u.mem_write(MM+3*4096+4,p32(val))
            return
        if name=='KeDelayExecutionThread':
            assert a==0 and b==0 and signed(self.q(c))==-110000
            self.now+=11*MS
            return 0
        raise AssertionError(name)

    def invoke(self,site,id=1,mode=None,flags=0,delta=0,rc=0):
        u=self.u
        args=[id,int(site==OFF) if mode is None else mode,flags,self.cfg(id)+delta]
        self.expect=args
        self.rc=rc
        pos=self.base+site
        before=len(self.sends)
        for i,k in enumerate(X):u.reg_write(k,0x1230000+i)
        for i,v in enumerate(args):u.reg_write(X[i],v)
        u.reg_write(SP,STACK+0x3ff0)
        u.emu_start(pos,pos+4,count=5000)
        assert u.reg_read(PC)==pos+4 and u.reg_read(SP)==STACK+0x3ff0,'did not rejoin'
        assert u.reg_read(X[0])==rc and len(self.sends)==before+1
        assert all(u.reg_read(X[i])==0x1230000+i for i in range(18,30))
        assert not self.maps and not self.handle and not self.timer and not self.armed
        self.calls+=1

    def arm(self,delay=11700,lead=-31,record=13127,age=26,magic=ONCE,pid=4,extra=0,offkw=None):
        begin=self.now
        self.invoke(OFF,**(offkw or {}))
        t=begin+lead*MS
        self.marker=st.pack('<IIqqqq',magic,pid,record,t,t+age*MS,133701234567891234)
        self.now=begin+delay*MS+extra
    def normal(self):
        assert self.mapping==pins and self.io()==3
        assert [a for a,t in self.edges]==[0,1,0,1] and self.timers==[110000,10000,30000,100000]
        times=[t for a,t in self.edges]+[self.sends[-1][1]]
        assert all(b-a>=ms*MS for a,b,ms in zip(times,times[1:],(11,1,3,10)))
        assert any('beforeInit' in m for m in self.logs)

def exercise(r):
    cases=0
    for id in (0,1):
        r.reset()
        r.invoke(ON,id,rc=0xc0123456)
        assert not r.events and not r.edges
        r.arm(offkw={'id':id})
        r.invoke(ON,id,rc=0x81234567)
        r.normal()
        r.invoke(ON,id)
        assert len(r.edges)==4
        cases+=1
        old=r.marker
        r.now+=2000*MS
        r.invoke(OFF,id)
        r.now+=2000*MS
        r.invoke(ON,id)
        assert r.marker==old and len(r.edges)==4
        cases+=1
    for kw in ({'magic':0},{'pid':1},{'record':0},{'age':-1},{'age':10001},
               {'delay':399},{'lead':-501},{'lead':1501},{'lead':1000,'delay':1250},
               {'offkw':{'rc':6}},{'offkw':{'mode':4}},{'offkw':{'id':0}},
               {'offkw':{'delta':0x28}},{'offkw':{'flags':1}}):
        r.reset();r.arm(**kw);r.invoke(ON)
        assert not r.edges and not r.mapping,kw
        cases+=1
    for kw in ({'id':2},{'flags':7},{'mode':1},{'delta':8}):
        r.reset();r.arm();r.invoke(ON,**kw)
        assert not r.edges and not r.mapping
        cases+=1
    for config in ({'height':1904},{'width':1280},{'dsc':0},{'second':0},{'links':1},{'seq':0}):
        r.reset();r.arm();r.setconfig(**config);r.invoke(ON)
        assert not r.edges and not r.mapping
        cases+=1
    for fault in ['no-key','type','length','truncated','absent','bad-irql','bad-qpc','irql-off','busy']:
        r.reset()
        if fault=='irql-off':r.irql=1
        r.arm()
        r.irql=2 if fault=='bad-irql' else 0
        if fault=='busy':r.u.mem_write(r.base+STATE+16,p32(1))
        if fault=='absent':r.marker=None
        if fault=='bad-qpc':r.hz=10000000
        r.fault=fault
        r.invoke(ON)
        assert not r.edges and not r.mapping
        r.irql=0
        r.invoke(ON)
        assert not r.edges
        cases+=1
    for fail in ['timer']+[f'map{i}' for i in pins]:
        r.reset();r.arm();r.fault=fail;r.invoke(ON,rc=1)
        assert not r.edges
        cases+=1
    for i in range(4):
        for addr,val in ((0,0x1c0),(4,0),(4,2),(4,7)):
            r.reset();r.arm()
            r.u.mem_write(MM+4096*i+addr,p32(val))
            r.invoke(ON)
            assert not r.edges
            cases+=1
    for i in range(1,5):
        for group in ['latch','timeout','early','late','drift']:
            r.reset();r.arm();r.fault=f'{group}{i}';r.invoke(ON,rc=6)
            assert any('abort release' in m for m in r.logs),r.fault
            assert r.io()==3 and r.edges[-1][0]==1 and len(r.edges)==i+1
            assert r.sends[-1][1]-r.edges[-1][1]>=10*MS
            r.invoke(ON);assert len(r.edges)==i+1
            cases+=1
    for delay,lead in ((600,-500),(4000,1500),(24*3600*1000,-20)):
        r.reset();r.arm(delay=delay,lead=lead);r.invoke(ON);r.normal()
        cases+=1
    # The same event within the tolerance window of a second OFF cannot be reused.
    r.reset();r.arm(delay=440,lead=0,age=100);r.invoke(ON);r.normal()
    r.invoke(OFF);r.now+=700*MS;r.invoke(ON);assert len(r.edges)==4
    cases+=1
    r.reset()
    for i in range(12):
        r.now+=1000*MS
        r.arm(record=13200+i);r.invoke(ON)
        assert len(r.edges)==(i+1)*4
        cases+=1
    return cases

def main():
    p=pefile.PE(str(OUTPUT),fast_load=True)
    p.parse_data_directories(directories=[1])
    total=0
    for base in (0x140000000,0x228ea0000,0x5d0c230000):
        r=Rig(p,base)
        cases=exercise(r)
        total+=cases
        print(f'{base:#x} {cases} cases / {r.calls} original command returns verified')
    print(f'{total} ARM64 simulations OK. Mock WDK and hardware, no real display test.')
if __name__=='__main__':main()
