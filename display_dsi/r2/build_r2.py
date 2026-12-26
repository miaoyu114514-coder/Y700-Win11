"""Build the termination-only r2 overlay against the checked-in .401 inputs."""
from pathlib import Path
import sys
import difflib
import zipfile
import argparse
import re

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import build as old

check = old.require
sha = old.digest
field = old.fields
seq = old.seq
TAG = old.TERM
INIT = old.INIT
TERM = "05 28\nFF 14\n05 10\nFF 50"
END = b"</DSIInitSequence>\n"
PANEL_TEMPLATE = "8ced73900ec9b33580fe2b61a923e33d1a9bf7be5332e931f46380ec39b8c2d8"

def init_bytes(profile):
    hits = re.findall(rb"<DSIInitSequence>.*?</DSIInitSequence>",profile,re.S)
    check(len(hits)==1,"expected one init sequence")
    return hits[0]

def validate(base, newer):
    check(sha(base)==old.ORIGINAL,"not the original _ROM")
    check(init_bytes(base)==init_bytes(newer),"initialization sequence changed")
    a,b=field(base.decode("ascii")),field(newer.decode("ascii"))
    check(set(b)==set(a)|{TAG} and TAG not in a and old.RETRY not in b, "field delta")
    check(seq(b[TAG])==seq(TERM),"unexpected DCS sequence")
    block=b"<DSITermSequence>\n 05 28\n FF 14\n 05 10\n FF 50\n</DSITermSequence>\n"
    check(newer.count(block)==1 and newer.replace(block,b'')==base,"only the shutdown block can be added")
    check(newer.index(block)==base.index(END)+len(END), "unexpected tag position")
    check(2*(len(newer)+1)<=4096,"keep one-page registry value")

def build():
    base=old.pinned(old.HERE/"Original.xml",old.ORIGINAL)
    oem=field(old.pinned(old.OEM,old.REF).decode('ascii'))
    fw=field(old.acpi_panel(old.pinned(old.OUT/'dsi-work/stage-r1-10397.aml',old.DP_FIRMWARE)))
    dts=old.pinned(old.AUX/"y700_panel_nt36523.dtsi",old.DTS).decode("utf8")
    kmd=old.pinned(old.GPU/"01-Adreno830/qcdxkm8750.sys",old.KMD)
    old.pinned(old.GPU/"02-Y700PlatformDisplay/qcdxkmext8750_piano.bin",old.EXT)
    check(seq(field(base.decode())[INIT])==seq(fw[INIT])==old.dts_packets(dts,"on"),"init source mismatch")
    off=seq(oem[TAG])
    check(off==seq(TERM),"OEM shutdown timings changed")
    check([p for p in off if p[0]!=0xff]==seq(fw[TAG])==old.dts_packets(dts,"off"),"off commands changed")
    kind,limit,_=old.tag_info(kmd,TAG)
    n=4+sum(4+len(row) for row in off)
    check(kind==5 and n<=limit,"KMD buffer type or capacity")
    rows=[f"<{TAG}>",*(" "+row.hex(" ").upper() for row in off),f"</{TAG}>",""]
    newer=base.replace(END,END+"\n".join(rows).encode("ascii"))
    validate(base,newer)
    return base,newer

def render():
    before,after=build()
    # Reuse the existing deployment and restore code. Only the accepted trial changes.
    template=old.pinned(old.HERE/'Panel.ps1',PANEL_TEMPLATE).decode('ascii')
    h1=sha((old.HERE/'Wake-r1.xml').read_bytes()).upper()
    check(template.count(h1)==1,"unexpected installer template")
    script=template.replace(h1,sha(after).upper()).replace('Wake-r1','Wake-r2')
    anchor='Test-DsiPlatform $class\n'
    check(script.count(anchor)==1,"missing preflight")
    guard="""$delta = "<DSITermSequence>~n 05 28~n FF 14~n 05 10~n FF 50~n</DSITermSequence>~n"
$anchor = "</DSIInitSequence>~n"
if ($trial -cne $original.Replace($anchor, $anchor + $delta)) { throw 'r2 must only add power-down delays' }
""".replace("~n",chr(96)+"n")
    script=script.replace(anchor,guard+anchor)
    diff="\n".join(difflib.unified_diff(before.decode().splitlines(),after.decode().splitlines(),
                                       "Original.xml","Wake-r2.xml",lineterm=""))+"\n"
    (HERE/'Original.xml').write_bytes(before)
    (HERE/'Wake-r2.xml').write_bytes(after)
    (HERE/'Panel.ps1').write_bytes(script.encode())
    (HERE/'changes.diff').write_bytes(diff.encode())
    print(f'Old={sha(before)} bytes={len(before)}\nR2={sha(after)} bytes={len(after)}')
    print(f'Init tag including delimiters unchanged={sha(init_bytes(after))} bytes={len(init_bytes(after))}')
    print(diff)

if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('--pack',action='store_true')
    args=parser.parse_args()
    render()
    if args.pack:
        path=old.OUT/'Y700-AuxOS-DSI-Wake-401-r2.zip'
        names=('Panel.ps1','Original.xml','Wake-r2.xml','changes.diff','README.md')
        with zipfile.ZipFile(path,'w',zipfile.ZIP_DEFLATED) as z:
            for name in names: z.write(HERE/name,name)
        with zipfile.ZipFile(path) as z:
            check(z.testzip() is None and all(z.read(n)==(HERE/n).read_bytes() for n in names),'bad archive')
        print(path,sha(path.read_bytes()))
