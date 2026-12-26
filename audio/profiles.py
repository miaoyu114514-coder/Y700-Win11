# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Extract only the board's 2 x 74 Music registers. No firmware is fetched."""
from pathlib import Path
import hashlib, struct, os

def stock(key,name,digest):
    data=Path(os.environ.get(key,'/root/y700-av/stock.'+name)).read_bytes()
    if hashlib.sha256(data).hexdigest()!=digest: raise ValueError('Unexpected TB322FU '+name)
    return data

def require(ok):
    if not ok: raise ValueError('Unexpected board, ACF or ACDB layout')

def main():
    b=stock('Y700_ACF','acf','9f2a14b4148c7dc4bc54f3a38d859a4939101e0e32387a626d62237b88074bb4')
    db=stock('Y700_ACDB','acdb','9d4b5fd0f21bb2fe1fd91fddeb97fe5f5acd3a9ccd0b8251c01103d47a879c47')
    de,do=struct.unpack_from('<II',db,0x2cca6)
    require(struct.unpack_from('<III',db,0x30656+de)==(1,0x49ea,0x08001019))
    n,off=struct.unpack_from('<II',db,0x3175e+do)
    require(n==1 and struct.unpack_from('<IIIHH',db,0x3e516+off)==(12,0,1,2,1))
    size,count,base,version=struct.unpack_from('<4I',b,52)
    require(size==count*64 and base+size<=len(b) and version==1)
    profiles={}
    for pos in range(base,base+size,64):
        ch,_,_,mode,kind,length,offset,_=struct.unpack_from('<4H4I',b,pos+20)
        if mode or kind!=4: continue
        require(b[pos+4:pos+12]==b'aw88461\0' and ch not in profiles and offset+length<=len(b))
        require(length==364 and struct.unpack_from('<I',b,offset+60)==(75,))
        regs=list(struct.iter_unpack('<HH',b[offset+64:offset+length]))
        require(regs.pop()==(255,0) and all(3<=a<=0x6d for a,v in regs))
        require(regs[1:3]==[(4,0xf240),(5,11)] and regs[3][0]==6)
        profiles[ch]='{'+','.join(f'{{0x{a:02x},0x{v:04x}}}' for a,v in regs)+'}'
        print(f'AW88461 channel {ch}, SYSCTRL=0x{regs[1][1]:04x} I2SCTRL=0x{regs[3][1]:04x}')
    require(set(profiles)=={0,1} and profiles[0]!=profiles[1])
    out=Path(__file__).resolve().parents[1]/'out/audio-work'
    out.mkdir(exist_ok=True,parents=True)
    (out/'profile.inc').write_text('static constexpr Reg profile[2][74]={\n'+profiles[0]+',\n'+profiles[1]+'};\n')
if __name__=='__main__': main()
