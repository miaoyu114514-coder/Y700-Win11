"""Offline replay of the original and candidate ARM64 cleanup using the captured frame."""
import itertools
import struct
from package import ROOT,WORK,BASE,PIL,CALL,must,pinned,PIL_HASH,pefile
from unicorn import Uc, UcError, UC_ARCH_ARM64, UC_MODE_ARM, UC_ERR_WRITE_UNMAPPED
from unicorn.arm64_const import (UC_ARM64_REG_PC as PC, UC_ARM64_REG_SP as SP,
    UC_ARM64_REG_X10 as X10, UC_ARM64_REG_X2 as X2, UC_ARM64_REG_X1 as X1, UC_ARM64_REG_X21 as X21)

frag=(ROOT/'out/dsi-work/r1-124-triage.bin').read_bytes()
def quad(p): return struct.unpack_from("<Q",frag,p)[0]
def word(p): return struct.unpack_from("<I",frag,p)[0]
s=word(0x2028)
t=s+0xbc0
base=quad(t+0xb8)-0x39b04
frame=s+quad(t+8)-quad(0x2048)
pa=quad(frag.index(b'CPER')+572)
length=quad(t+32)
must(quad(frame+8)==base+0x4a05c and word(frame+16)==0xffffffff,"not the recorded cleanup")
must(pa==0x9ee00000 and length==0x3a80000 and quad(t+0x60)==quad(t+16),"check memory layout")
must(quad(s+0x60)==0xffffbb02f76e8038,"wrong crash")
# Simulated addresses for the code, WDF context, stack and the inaccessible target.
CTX,STACK,TARGET=0x200000,0x300000,0x400000
def emulator(img,b):
    u=Uc(UC_ARCH_ARM64,UC_MODE_ARM)
    u.mem_map(b,0x72000)
    u.mem_write(b,pefile.PE(data=img).get_memory_mapped_image())
    u.mem_map(CTX,4096)
    u.mem_map(STACK,4096)
    return u

def run(u,b,ret,rc,phy,size,state):
    saved=bytearray(frag[frame:frame+64])
    struct.pack_into('<QI',saved,8,ret,rc)
    u.mem_write(STACK,bytes(saved))
    # WDF context is modelled, not present in full in the fragment.
    ctx=bytearray(0x168)
    struct.pack_into('<QQI',ctx,0xe0,TARGET,phy,size)
    struct.pack_into('<I',ctx,0x10c,state)
    u.mem_write(CTX,bytes(ctx))
    u.reg_write(SP,STACK)
    u.reg_write(X21,CTX)
    try:
        u.emu_start(b+CALL,b+0x8f98,count=90)
    except UcError as ex:
        if ex.errno!=UC_ERR_WRITE_UNMAPPED: raise
        must(u.reg_read(PC)==b+0x39b04 and u.reg_read(X10)==TARGET and
             u.reg_read(X1)==0 and u.reg_read(X2)==size,"unexpected write")
        return 'fill'
    must(u.reg_read(PC)==b+0x8f98,"did not rejoin cleanup")
    must(u.mem_read(STACK,len(saved))==saved and u.mem_read(CTX,len(ctx))==ctx and
         u.reg_read(SP)==STACK and u.reg_read(X21)==CTX,"state mutated")
    return 'no-fill'

before=pinned(BASE/'qcpil.sys',PIL_HASH)
after=(PIL/'qcpil.sys').read_bytes()
cases, changed = 0,0
for b in [base & 0xffffffff,0x140000000,0x1fffc0000]:
    old=emulator(before,b)
    new=emulator(after,b)
    retaddrs=[0x3b20,0x3bc4,0x43fc,0x49de0,0x49e3c,0x4a05c]
    for off,rc,(addr,n),state in itertools.product(retaddrs,[0xffffffff,0xc0000001,0,1],
            [(pa,length),(pa+4096,length),(pa,length-4096),(pa+(1<<32),length),
             (0x9d200000,0x1900000),(0x9ed80000,0x7c000)], [0,1]):
        args=(b,(b+off)|(base & 0xffff000000000000),rc,addr,n,state)
        a=run(old,*args)
        z=run(new,*args)
        target=(off==0x4a05c and rc>>31 and addr==pa and n==length and state==0)
        must(a==('no-fill' if state else 'fill'), "old guard mismatch")
        must(z==('no-fill' if target else a),f"mismatch {args} {a} {z}")
        cases+=1
        changed+=int(a!=z)
print(f"PASS {cases} cleanup paths ({changed} matched, {cases-changed} unchanged).")
print("Recorded case: old +0x39b04 store to unavailable memory; new +0x8f98 cleanup with status intact.")
print("Synthetic WDF context and address translations. Hardware and later teardown not emulated.")
