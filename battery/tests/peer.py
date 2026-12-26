"""Synthetic ADSP endpoint living only in the dedicated QEMU guest RAM file."""
import mmap, struct, time
from pathlib import Path
assert Path.cwd().parent==Path('/tmp') and Path.cwd().name.startswith('y7-battery.')
while not (Path('serial.log').exists() and b'VM reserved SMEM' in Path('serial.log').read_bytes()):
    time.sleep(.05)
with open('ram.bin','r+b') as file:
    mem=mmap.mmap(file.fileno(),0x200000,offset=0x81d00000-0x40000000)
def w(at,*vals):
    struct.pack_into('<'+'I'*len(vals),mem,at,*vals)
def r(at):
    return struct.unpack_from('<I',mem,at)[0]
mem[:]=bytes(len(mem))
p=0x10000
cur=p+32
def item(i,n):
    global cur
    w(cur,(i<<16)|0xa5a5,n,0,0)
    cur+=16+n
    return cur-n
s=item(443,344)
w(s,0x504d5324,1,2,0x10010,0)
mem[s+20:s+32]=b'slave-kernel'
w(s+36,2)
d=item(478,32); tx=item(479,16384); rx=item(480,16384)
w(p,0x54525024,0x20000,0x10000,cur-p,0x10000)
w(0x1ff020,p,65536,0,0x20000,32)
w(0x1ff000,0x434f5424,1,1)
print('SMEM initialized')
def send(cmd,cid,v,body=b''):
    blob=struct.pack('<HHI',cmd,cid,v)+body
    blob+=bytes(-len(blob)%8)
    head=r(d+12)
    for b in blob:
        mem[rx+head]=b
        head=(head+1)%16384
    w(d+12,head)
send(0,1,1)
name=b'PMIC_RTR_ADSP_APPS\0'
send(2,9,len(name),name)
cycle=0
while True:
    tail,head=r(d),r(d+4)
    if tail==head:
        time.sleep(.003)
        continue
    cmd,cid,v=struct.unpack_from('<HHI',mem,tx+tail)
    pos=tx+tail+8
    step=8
    if cmd==0: send(1,1,1)
    elif cmd==2:
        assert mem[pos:pos+v]==name
        step+=(v+7)&~7
        send(4,cid,0)
        send(5,9,1,struct.pack('<II',1024,42))
    elif cmd==5: step+=8*v
    elif cmd==9:
        size,left,owner,kind,op,bid,prop,value=struct.unpack_from('<8I',mem,pos)
        assert (size,left,owner,kind,bid,value)==(24,0,32778,1,0,0)
        assert (op,prop) in [(0x30,4),(0x30,7),(0x30,0),(0x32,0),(0x30,2)]
        step+=32
        if prop==4: cycle+=1
        ac=int(cycle>1)
        val=ac if op==0x32 else {4:7500 if cycle>=9 else 7300+100*ac,7:4012000,0:2-ac,2:1}[prop]
        print('GET',cycle,op,prop,val)
        send(14,9,v)
        if not 3<=cycle<=8:
            send(9,9,1,struct.pack('<8I',24,0,32778,1,op,prop,val,0))
    else: assert cmd in [1,4,6,14],cmd
    w(d,(tail+step)%16384)
