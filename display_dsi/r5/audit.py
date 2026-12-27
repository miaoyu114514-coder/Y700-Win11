"""Read back PE invariants of the *signed* .401 trial and standby companion."""
from link401 import *
import re

def sections(p):
    return {s.Name.strip(b'\0').decode():s for s in p.sections}

def image_guard(p):
    h=p.OPTIONAL_HEADER
    check(p.FILE_HEADER.Machine==0xaa64 and h.Magic==0x20b,'not native ARM64')
    check(not (h.DllCharacteristics&0x4160)^0x4160,'lost ASLR/NX/CFG')
    check(p.DIRECTORY_ENTRY_LOAD_CONFIG.struct.GuardFlags&0x500==0x500,'control flow guard')
    check(h.DATA_DIRECTORY[4].Size>0 and p.verify_checksum(),'signature or PE checksum')
    check(h.DATA_DIRECTORY[4].VirtualAddress+h.DATA_DIRECTORY[4].Size==len(p.__data__),'extra overlay')
    pos=h.SizeOfHeaders
    end=h.SectionAlignment
    for sec in p.sections:
        check(sec.PointerToRawData==pos and sec.VirtualAddress==end,'section gap or overlap')
        pos+=sec.SizeOfRawData
        end+=align(sec.Misc_VirtualSize,h.SectionAlignment)
        check(sec.Characteristics&0xa0000000!=0xa0000000,'writable code')
    check(end==h.SizeOfImage and pos==h.DATA_DIRECTORY[4].VirtualAddress,'unexpected image bounds')

def imports(p):
    return [(d.dll,[(i.name,i.address) for i in d.imports]) for d in p.DIRECTORY_ENTRY_IMPORT]

def audit():
    raw,p=source()
    data=OUTPUT.read_bytes()
    trial=pefile.PE(data=data)
    service=pefile.PE(str(WORK/'Y700R5Epoch.exe'))
    image_guard(trial)
    image_guard(service)
    check(service.OPTIONAL_HEADER.Subsystem==2 and trial.OPTIONAL_HEADER.Subsystem==1,'subsystem')
    check({d.dll.lower() for d in service.DIRECTORY_ENTRY_IMPORT}=={b'kernel32.dll',b'advapi32.dll',b'wevtapi.dll'},'service imports')
    check(not any(re.search(rb'Suspend|DeviceIoControl|CreateFile|PowerState|RegOpen|CreateProcess|InitiateShutdown|ExitWindows',f)
                  for d in service.DIRECTORY_ENTRY_IMPORT for f in (i.name for i in d.imports)),'unexpected service capability')
    check(imports(trial)==imports(p),'import tables changed')
    for key in ('AddressOfEntryPoint','ImageBase','DllCharacteristics','SectionAlignment','FileAlignment','Subsystem'):
        check(getattr(trial.OPTIONAL_HEADER,key)==getattr(p.OPTIONAL_HEADER,key),key)
    for i,(d,old) in enumerate(zip(trial.OPTIONAL_HEADER.DATA_DIRECTORY,p.OPTIONAL_HEADER.DATA_DIRECTORY)):
        if i!=4:check(d.VirtualAddress==old.VirtualAddress and d.Size==old.Size+(72 if i==3 else 0),d.name)
    orig,after=sections(p),sections(trial)
    check(set(after)==set(orig)|{'.r5code','.r5const','.r5state'},'section set')
    meta=json.loads((WORK/'layout.json').read_text())
    check(meta['source']==SOURCE and meta['object']==sha((WORK/'PanelR5.obj').read_bytes()),'build inputs')
    # Compare every raw byte of the old sections after accounting for:
    # two BL words, the two debug directory raw offsets, and 72 bytes of
    # contiguous ARM64 unwind entries in previously unused .pdata padding.
    for name,s in orig.items():
        v=after[name]
        for key in ('VirtualAddress','Characteristics','SizeOfRawData'):
            check(getattr(s,key)==getattr(v,key),name+' '+key)
        check(v.PointerToRawData-s.PointerToRawData==512 and
              v.Misc_VirtualSize-s.Misc_VirtualSize==(72 if name=='.pdata' else 0),'section relocation')
        expected=bytearray(s.get_data())
        if name=='.rdata':
            for entry in p.DIRECTORY_ENTRY_DEBUG:
                off=entry.struct.get_field_absolute_offset('PointerToRawData')-s.PointerToRawData
                put32(expected,off,get32(expected,off)+512)
        if name=='.text':
            for site,fn in CALLS.items():
                pos=site-s.VirtualAddress
                instruction=get32(v.get_data(),pos)
                check(instruction>>26==37 and site+4*(instruction&0x3ffffff)==meta['symbols'][fn],'dispatch')
                put32(expected,pos,instruction)
        if name=='.pdata':expected[0xc718:0xc760]=v.get_data()[0xc718:0xc760]
        check(v.get_data()==expected,'unexpected original bytes in '+name)
    code=after['.r5code']
    check(not any(after['.r5state'].get_data()),'stale state')
    check(code.Characteristics==0x68000020 and after['.r5const'].Characteristics==0x48000040 and
          after['.r5state'].Characteristics==0xc8000040,'memory permissions')
    md=cs.Cs(cs.CS_ARCH_ARM64,cs.CS_MODE_LITTLE_ENDIAN)
    md.detail=True
    got={i.address:i for i in md.disasm(code.get_data()[:code.Misc_VirtualSize],CODE)}
    check(len(got)*4==code.Misc_VirtualSize,'code decode')
    for a,kind,name,target in meta['refs']:
        if kind==2:
            check(get32(trial.get_data(a,4),0)==target,'unwind address')
            continue
        i=got[a]
        if kind==3:ok=i.mnemonic in ('b','bl') and i.operands[0].imm==target
        elif kind==4:ok=i.mnemonic=='adrp' and i.operands[1].imm==target&-4096
        elif kind==6:ok=i.mnemonic=='add' and i.operands[-1].imm==target&4095
        elif kind==7:ok=i.mnemonic in ('ldr','str') and i.operands[1].mem.disp==target&4095
        else:ok=False
        check(ok,f'link mismatch {name} {a:#x}')
    entries=list(st.iter_unpack('<II',trial.get_data(0x541000,0xc760)))
    check(all(a<b for (a,_),(b,_) in zip(entries,entries[1:])),'exception table sort')
    for i,(pc,x) in enumerate(entries[-9:]):
        hdr=get32(trial.get_data(x,4),0)
        end=pc+(hdr&0x3ffff)*4
        stop=entries[-9+i+1][0] if i<8 else CODE+code.Misc_VirtualSize
        check(got[pc].mnemonic=='pacibsp' and end==stop and not hdr&0x1c0000,'unwind range')
        check(any(got[a].mnemonic=='autibsp' for a in range(pc,end,4)),'return authentication')
    init=lambda b:re.search(rb'<DSIInitSequence>.*?</DSIInitSequence>',b,re.S).group(0)
    original=init((HERE.parent/'Original.xml').read_bytes())
    check(original==init((HERE.parent/'r4/Wake-r4.xml').read_bytes()),'DSI boot sequence')
    print('Signed ARM64 binaries, CFG, ASLR, NX, GS, PAC, checksums and section layout OK')
    print('All 11 existing sections compared. Only two BL, two debug file offsets and appended unwind metadata changed.')
    print(f'{len(entries)} sorted runtime functions, {len(meta["refs"])} object relocations checked. Entry and imports preserved.')
    print('Original r4 boot block matched:',len(original),sha(original))
    print('QCDX:',sha(data))
    print('Epoch:',sha((WORK/'Y700R5Epoch.exe').read_bytes()))
if __name__=='__main__':audit()
