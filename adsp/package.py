"""Offline build for one specific Y700 TB322FU driver image. Never opens a device."""
from pathlib import Path
from hashlib import sha256
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT / "out/adsp-work"
BASE = ROOT / "out/y700-sm8750-base/Drivers/qcpil.inf_arm64_e6d599dd2cc31291"
TREE = ROOT / "out/y700-tree"
PIL = WORK / "PIL-guard"
DIAG = WORK / "TrEE-diagnostic"
sys.path.insert(0, str(WORK/"tooldeps"))
import pefile

PIL_HASH = "d75c180bede9a0154bddaca99a1dc333024b1cf35fe86d393878d5f663926095"
LEAF_HASH = "1416ec6c5eac79b3e003ba9c895ac7cb7c70cd2b57444309e74f7b033f31f5f2"
INF_HASH = "5ef53415c255e8ae14ac6587302d103211b19de59f1dc8b74459aa2fae158e98"
CALL = 0x8f0c
LEAF = 0x3b7b4

def must(test, msg):
    if not test:
        raise ValueError(msg)

def pinned(path, h):
    d = path.read_bytes()
    must(sha256(d).hexdigest()==h, f"unexpected input {path}")
    return d

def once(text, before, after):
    must(text.count(before)==1, f"ambiguous source: {before[:45]}")
    return text.replace(before, after)

def expected_body():
    # Start from the pinned, intact input. The release is signed as a separate local test build.
    data = pinned(BASE/"qcpil.sys", PIL_HASH)
    leaf = pinned(WORK/"cleanup.bin", LEAF_HASH)
    pe = pefile.PE(data=data)
    text = pe.sections[0]
    cert = pe.OPTIONAL_HEADER.DATA_DIRECTORY[4]
    must(pe.FILE_HEADER.Machine==0xaa64 and text.Name.rstrip(b'\0')==b'.text', "ARM64 .text")
    must(text.VirtualAddress+text.Misc_VirtualSize==LEAF and len(leaf)==68, "leaf layout")
    must(text.VirtualAddress+text.SizeOfRawData>=LEAF+len(leaf), "section full")
    must(text.Characteristics & 0xE0000000 == 0x60000000, "non-writable RX required")
    must(cert.VirtualAddress+cert.Size==len(data), "file layout")
    for addr, pattern in [(0x8e00,'7f2303d5f353bda9'),(0x8e10,'fd7bbfa9fd030091'),
                          (CALL,'a80e41b948040035'), (0x8f14,'a2f240b901008052'),
                          (0x4a058,'6afbfe9706000014'),(0xa3f4,'e87600f9a83b40f9')]:
        must(pe.get_data(addr,8)==bytes.fromhex(pattern), "unexpected layout at "+hex(addr))
    off = pe.get_offset_from_rva(LEAF)
    must(data[off:off+len(leaf)]==bytes(len(leaf)), "nonempty .text extension")
    body = bytearray(data[:cert.VirtualAddress])
    body[off:off+len(leaf)] = leaf
    struct.pack_into("<I", body, text.get_file_offset()+8, text.Misc_VirtualSize+len(leaf))
    struct.pack_into("<I", body, pe.get_offset_from_rva(CALL), 0x94000000 | ((LEAF-CALL)//4))
    certoff = cert.get_file_offset()
    cksum = pe.OPTIONAL_HEADER.get_field_absolute_offset("CheckSum")
    body[certoff:certoff+8] = bytes(8)
    body[cksum:cksum+4] = bytes(4)
    return body, certoff, cksum

def build():
    PIL.mkdir(exist_ok=True)
    DIAG.mkdir(exist_ok=True)
    body, _, cs = expected_body()
    struct.pack_into('<I', body, cs, pefile.PE(data=bytes(body)).generate_checksum())
    (PIL/'qcpil.sys').write_bytes(body)
    inf = pinned(BASE/"qcpil.inf", INF_HASH).decode("utf16")
    for before, after in (
        ("12/08/2026,5392.9000.0.6","12/26/2026,5392.9000.0.7"),
        ("0xB8200000","0x9EE00000"), ("0x05780000","0x03A80000"),
        ('"Qualcomm Incorporated"', '"Y700 Local Test"'),
        ('PIL.DeviceDesc = "Qualcomm(R) Peripheral Image Loader Device"', 'PIL.DeviceDesc = "Y700 ADSP PIL cleanup guard (test)"'),
        ('PIL.SVCDESC = "Qualcomm(R) Peripheral Image Loader Device"', 'PIL.SVCDESC = "Y700 ADSP PIL cleanup guard (test)"'),
    ):
        inf = once(inf,before,after)
    must("DoNotReturnMemoryToHLOS,%REG_DWORD%,1" in inf,"reservation policy")
    (PIL/'qcpil.inf').write_bytes(inf.encode("utf16"))
    tree_inf = pinned(TREE/"pkg/Y700TrEE.inf","febf0a13005a2f702af35a271d3acD382af3ccedf9410198904a185a689ac273".lower()).decode('ascii')
    tree_inf = once(tree_inf,'12/24/2026,5392.042.0.5','12/26/2026,5392.042.0.6')
    tree_inf = once(tree_inf,'Clean SM8750 TrEE / PassThrough Driver','SM8750 TrEE (PAS diagnostic test)')
    (DIAG/'Y700TrEE.inf').write_bytes(tree_inf.encode('ascii'))

def verify_body():
    ref, off, cs = expected_body()
    raw = (PIL/'qcpil.sys').read_bytes()
    pe = pefile.PE(data=raw)
    cert = pe.OPTIONAL_HEADER.DATA_DIRECTORY[4]
    must(cert.VirtualAddress==len(ref) and cert.Size>0 and len(raw)==len(ref)+cert.Size, "missing test signature")
    got=bytearray(raw[:len(ref)])
    got[off:off+8]=bytes(8)
    got[cs:cs+4]=bytes(4)
    must(got==ref,"unexpected code or header changes")
    must(pe.generate_checksum()==pe.OPTIONAL_HEADER.CheckSum, "PE checksum")
    print("Verified signed ARM64 image. All other code/data bytes identical.")

if __name__ == '__main__':
    if sys.argv[1:]==['verify']: verify_body()
    else: build()
