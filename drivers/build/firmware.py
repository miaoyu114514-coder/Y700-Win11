"""Accept exactly the stock TB322FU CSOT image and emit a bounded, immutable download plan."""
from pathlib import Path
import hashlib, struct, sys
ROOT=Path(__file__).resolve().parents[2]
FW=ROOT/'drivers_prep/firmware/novatek_ts_csot_3k_fw.bin'
SHA='413216d0e8738078414fa681262439ab6d1c181f02974215e0394f102fcc08dc'

def parse(data):
    if len(data)!=253952 or data[-3:]!=b'NVT': raise ValueError('firmware size or trailer')
    a,b,c,d,e,f,g,h=struct.unpack_from('<8I',data)
    addr,size,off,crc=struct.unpack_from('<4I',data,0xf0)
    if (a,b,c,d,e,f,addr,size,off)!=(0x250,0,0x1fc2b,0x22000,0x100000,0x158bf,0x1158c0,255,0):
        raise ValueError('wrong panel / unexpected SRAM layout')
    parts=[(b,a,c+1,g),(e,d,f+1,h),(addr,0,256,0),(addr+256,256,256,0)]
    if any(offset+n>len(data) or dst+n>0x115ac0 for dst,offset,n,_ in parts): raise ValueError('range')
    if hashlib.sha256(data).hexdigest()!=SHA: raise ValueError('stock image digest mismatch')
    return parts

def emit(out):
    data=FW.read_bytes(); parts=parse(data)
    with out.open('w', encoding='ascii') as file:
        file.write('static const Part parts[]={\n')
        for p in parts: file.write('    {%s},\n'%','.join(map(hex,p)))
        file.write('};\nstatic const uint8_t image[]={\n')
        for i in range(0,len(data),32): file.write(','.join(map(str,data[i:i+32]))+',\n')
        file.write('};\n_Static_assert(sizeof(image)==Y700_TOUCH_FW_RAW_SIZE,"image size");\n')
    print('TB322FU firmware',SHA, 'payload',sum(p[2] for p in parts),'bytes')
if __name__=='__main__': emit(Path(sys.argv[1]))
