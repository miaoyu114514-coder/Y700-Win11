"""Offline static link for this project's .401 ARM64 display test image only.
Two direct calls at the panel power boundary, no live memory edits or new imports.
Require the archived, already customized .401 and an exact r4 configuration.
"""
from pathlib import Path
import hashlib
import json
import sys
import struct as st

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WORK = ROOT/'out/dsi-work/r5/build'
sys.path.insert(0,str(ROOT/'out/adsp-work/tooldeps'))
import pefile
import capstone as cs

ORIG = ROOT/'out/y700-adreno830-401/01-Adreno830/qcdxkm8750.sys'
SOURCE = '5949e773db2d1c6d43f15d05b6b8c76002fb4088a28f7271d0e49726517b2229'
R4 = '16179e5fe67059f6ab5f85d2c678c636c9f3ea331d5c5feee87373b3f0db5fb8'
OUTPUT = WORK/'qcdxkm8750.sys'
COOKIE = 0x389740
GS = 0x248b50
CALLS = {0x19e168: 'PanelOff', 0x1a00a4: 'PanelOn'}
BIND = dict(Send401=0x19f768, Config401=0x441ca0, Links401=0x3e7150,
            __security_cookie=COOKIE, __security_check_cookie=GS)
API = set('''DbgPrintEx ExAllocateTimer ExDeleteTimer ExSetTimer KeDelayExecutionThread
KeGetCurrentIrql KeQueryPerformanceCounter KeStallExecutionProcessor KeWaitForSingleObject
MmMapIoSpaceEx MmUnmapIoSpace RtlInitUnicodeString ZwClose ZwOpenKey ZwQueryValueKey'''.split())
CODE,CONST,STATE = 0x71f000,0x720000,0x721000
PEND=0x541000+0xc718
EXTRA=0x200
SPECS=[(b'.r5code',CODE,0x68000020),(b'.r5const',CONST,0x48000040),(b'.r5state',STATE,0xc8000040)]
def check(ok, why):
    if not ok:
        raise ValueError(why)
def sha(raw):
    return hashlib.sha256(raw).hexdigest()
def align(n,k):
    return (n+k-1)&-k
def get32(b,off):
    return st.unpack_from('<I',b,off)[0]
def put32(b,off,val):
    st.pack_into('<I',b,off,val)
def source():
    b=ORIG.read_bytes()
    check(sha(b)==SOURCE and sha((HERE.parent/'r4/Wake-r4.xml').read_bytes())==R4,'baseline mismatch')
    p=pefile.PE(data=b)
    opt=p.OPTIONAL_HEADER
    check((p.FILE_HEADER.Machine,p.FILE_HEADER.NumberOfSections,opt.ImageBase,opt.SizeOfHeaders,
           opt.FileAlignment,opt.SectionAlignment,opt.SizeOfImage)==
          (0xaa64,11,0x140000000,0x400,0x200,0x1000,CODE),'unexpected .401 layout')
    check(p.DIRECTORY_ENTRY_LOAD_CONFIG.struct.SecurityCookie==opt.ImageBase+COOKIE,'GS')
    check(p.get_data(GS,20).hex()=='100a00b010a243f91f0010eba10b0054c0035fd6','GS boundary')
    check(p.get_data(0x19e168,4).hex()=='80050094' and p.get_data(0x1a00a4,4).hex()=='b1fdff97','call sites')
    pdata=opt.DATA_DIRECTORY[3]
    check((pdata.VirtualAddress,pdata.Size)==(0x541000,0xc718),'pdata')
    check(p.sections[4].Name.strip(b'\0')==b'.pdata' and p.sections[4].SizeOfRawData==0xc800,'pdata space')
    check(not any(p.get_data(PEND,0xe8)),'occupied pdata')
    check(p.FILE_HEADER.PointerToSymbolTable==0 and
          all(not s.PointerToRelocations and not s.PointerToLinenumbers for s in p.sections),'unhandled raw locations')
    cert=opt.DATA_DIRECTORY[4]
    check(cert.VirtualAddress==0x562000 and cert.Size==0x750 and
          cert.VirtualAddress+cert.Size==len(b),'unexpected .401 end')
    return b,p

def bl(site,dest):
    check((dest-site)%4==0 and -(1<<27)<=dest-site<(1<<27),'call range')
    return 0x94000000 | ((dest-site)//4&0x03ffffff)

def relocate(w,kind,pc,addr):
    # Only relocations actually used by PanelR5.obj, no absolute addresses.
    if kind==2:  # ARM64_ADDR32NB in unwind entries
        check(PEND<=pc<PEND+0xe8 and addr in (CODE,CONST),'runtime function')
        return w+addr
    if kind==3:
        check(w in (0x14000000,0x94000000),'direct call opcode')
        return w | (bl(pc,addr)&0x03ffffff)
    if kind==4:
        check((w&0xffffffe0)==0x90000000,'ADRP encoding')
        d=(addr>>12)-(pc>>12)
        check(-(1<<20)<=d<(1<<20),'ADRP distance')
        return w|((d&3)<<29)|(((d>>2)&0x7ffff)<<5)
    if kind==6:
        check((w&0xfffffc00)==0x91000000,'unhandled ADD')
        return w|((addr&0xfff)<<10)
    if kind==7:
        check((w&0xfffffc00) in (0xf9400000,0xf9000000),'unhandled 64-bit load/store')
        check(addr%8==0,'aligned slot')
        return w|((addr&0xfff)<<7)
    raise ValueError(f'unknown relocation {kind}')

def extension(obj,p):
    # Keep the runtime function directory contiguous in its original section.
    rooms={CODE:bytearray(),CONST:bytearray(),STATE:bytearray(),PEND:bytearray()}
    bases={'.text':CODE,'.xdata':CONST,'.rdata':CONST,'.bss':STATE,'.data':STATE,'.pdata':PEND}
    machine,count,_,ptr,nsym,opt,flags=st.unpack_from('<HHIIIHH',obj)
    check(machine==0xaa64 and not opt and not flags and 5<count<80 and nsym<512,'object format')
    strings=obj[ptr+18*nsym:]
    def string(n):return strings[n:strings.index(b'\0',n)].decode('ascii')
    sections={}
    for i in range(1,count+1):
        name,_,_,size,raw,rel,_,nr,_,attr=st.unpack_from('<8sIIIIIIHHI',obj,20+(i-1)*40)
        name=name.rstrip(b'\0').decode()
        if name.startswith('/'):name=string(int(name[1:]))
        if name=='.llvm_addrsig' and not nr:continue
        check(name in bases and 0<=size<=4096,'unhandled COFF section '+name)
        base=bases[name]
        buf=rooms[base]
        boundary=1<<(((attr>>20)&15)-1)
        offset=align(len(buf),boundary)
        buf.extend(bytes(offset-len(buf)))
        data=bytes(size) if name=='.bss' else obj[raw:raw+size]
        check(len(data)==size,'truncated')
        buf.extend(data)
        check(len(buf)<= (0xe8 if base==PEND else 4096),'capacity')
        sections[i]=(base,offset,size,rel,nr)
    syms={}
    publics={}
    unresolved=set()
    imports={'__imp_'+a.name.decode():a.address-p.OPTIONAL_HEADER.ImageBase
             for table in p.DIRECTORY_ENTRY_IMPORT for a in table.imports
             if a.name and a.name.decode() in API}
    check(len(imports)==len(API),'original imports required')
    ext={**BIND,**imports}
    i=0
    while i<nsym:
        name,v,sn,_,sc,aux=st.unpack_from('<8sIhHBB',obj,ptr+18*i)
        name=string(get32(name,4)) if not name[:4].strip(b'\0') else name.rstrip(b'\0').decode()
        if sn>0 and sn in sections:
            base,offset,size,_,_=sections[sn]
            check(v<=size,'symbol bounds')
            syms[i]=(name,base+offset+v)
            if not name.startswith(('.', '?')) and sc in (2,3):
                publics[name]=base+offset+v
        elif not sn:
            check(v==0 and name in ext,'unapproved external '+name)
            syms[i]=(name,ext[name])
            unresolved.add(name)
        i+=1+aux
    check(unresolved==set(ext),'dependency change')
    refs=[]
    for base,offset,size,rel,nr in sections.values():
        buf=rooms[base]
        for j in range(nr):
            o,sym,kind=st.unpack_from('<IIH',obj,rel+10*j)
            check(o+4<=size and o%4==0 and (base==CODE or base==PEND and kind==2),'fixup outside text/pdata')
            name,addr=syms[sym]
            pos=offset+o
            w=get32(buf,pos)
            put32(buf,pos,relocate(w,kind,base+pos,addr))
            refs.append([base+pos,kind,name,addr+(w if kind==2 else 0)])
    entries=list(st.iter_unpack('<II',rooms[PEND]))
    check(len(entries)==9 and all(CODE<=a<CODE+len(rooms[CODE]) and CONST<=u<CONST+len(rooms[CONST])
          and (u&3)==0 for a,u in entries),'unwind indexes')
    check({a for a,_ in entries}=={a for a in publics.values() if CODE<=a<CONST},'missing unwind')
    check(not any(rooms[STATE]),'state must start empty')
    return rooms,dict(symbols=publics,imports=imports,refs=refs)

def build():
    src,p=source()
    obj=(WORK/'PanelR5.obj').read_bytes()
    rooms,meta=extension(obj,p)
    opt=p.OPTIONAL_HEADER
    dh=opt.SizeOfHeaders
    cert=opt.DATA_DIRECTORY[4]
    # Increase the PE file header by one FileAlignment unit. No original
    # virtual addresses change. Retain all flags and the original load config.
    img=bytearray(src[:dh])+bytearray(EXTRA)+bytearray(src[dh:cert.VirtualAddress])
    def ofs(rva):return p.get_offset_from_rva(rva)+EXTRA
    def field(o,key,v,shift=0):put32(img,o.get_field_absolute_offset(key)+shift,v)
    for sec in p.sections:
        field(sec,'PointerToRawData',sec.PointerToRawData+EXTRA)
    for dbg in p.DIRECTORY_ENTRY_DEBUG:
        st1=dbg.struct
        check(st1.PointerToRawData==p.get_offset_from_rva(st1.AddressOfRawData),'debug raw pointer')
        field(st1,'PointerToRawData',st1.PointerToRawData+EXTRA,EXTRA)
    field(opt,'SizeOfHeaders',dh+EXTRA)
    field(opt,'CheckSum',0)
    field(cert,'Size',0)
    field(cert,'VirtualAddress',0)
    sym=meta['symbols']
    for site,name in CALLS.items():
        check(get32(img,ofs(site))==bl(site,BIND['Send401']),'command target')
        put32(img,ofs(site),bl(site,sym[name]))
    size=len(rooms[PEND])
    img[ofs(PEND):ofs(PEND)+size]=rooms[PEND]
    field(p.sections[4],'Misc_VirtualSize',p.sections[4].Misc_VirtualSize+size)
    field(opt.DATA_DIRECTORY[3],'Size',opt.DATA_DIRECTORY[3].Size+size)
    head=p.sections[-1].get_file_offset()+40
    code,init=opt.SizeOfCode,opt.SizeOfInitializedData
    for name,rva,flags in SPECS:
        data=rooms[rva]
        length=align(len(data),opt.FileAlignment)
        check(len(img)%opt.FileAlignment==0 and head+40<=dh+EXTRA,'PE alignment')
        st.pack_into('<8sIIIIIIHHI',img,head,name,len(data),rva,length,len(img),0,0,0,0,flags)
        img+=data+bytes(length-len(data))
        head+=40
        if flags&32:code+=length
        else:init+=length
    st.pack_into('<H',img,p.FILE_HEADER.get_field_absolute_offset('NumberOfSections'),11+len(SPECS))
    field(opt,'SizeOfImage',STATE+0x1000)
    field(opt,'SizeOfCode',code)
    field(opt,'SizeOfInitializedData',init)
    field(opt,'CheckSum',pefile.PE(data=bytes(img),fast_load=True).generate_checksum())
    meta.update(source=SOURCE,object=sha(obj),unsigned=sha(img),calls=CALLS,bindings=BIND)
    (WORK/'layout.json').write_text(json.dumps(meta,indent=2)+'\n',encoding='utf-8')
    OUTPUT.write_bytes(img)
    print('Static link:',len(img),'bytes, section sizes', [len(a) for a in rooms.values()])
    print('New symbols:',{a:hex(b) for a,b in sym.items()})
if __name__=='__main__':build()
