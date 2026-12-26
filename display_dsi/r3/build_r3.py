"""Build the .401 panel-only r3 experiment, never write to a device."""
from pathlib import Path
import difflib
import sys
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent/"r2"))
import build_r2 as r2
from build_r2 import check, sha, old, field, seq, init_bytes

R2 = "7022e315bcfdc0f1df9e98af8fb1f3251bc5195f1b7237bc8e490d9354011e57"
R2_SCRIPT = "dc021a1ef5ce0cbfbb5bbf486e2d4295d1ce1aeb94fc33ba9897e3ce42c463be"
PREV = b"<DSITermSequence>\n 05 28\n FF 14\n 05 10\n FF 50\n</DSITermSequence>"
TRIAL = b"<DSITermSequence>\n 05 28\n FF 64\n</DSITermSequence>"

def verify(base,trial):
    check(sha(base)==R2 and base.count(PREV)==1,"Require proven r2 input")
    check(trial.count(TRIAL)==1 and trial.replace(TRIAL,PREV)==base,"shutdown change only")
    a,b=field(base.decode()),field(trial.decode())
    check(init_bytes(base)==init_bytes(trial),"init changed")
    check(sha(init_bytes(trial))=="b09616141854bcecd50431488bcfa3d5871db1f76de5fa90a0e73be38bbc7623","baseline init")
    check(a.keys()==b.keys() and [k for k in b if b[k]!=a[k]]==[old.TERM],"field delta")
    off=seq(b[old.TERM])
    check(off==[b"\x05\x28",b"\xff\x64"],"display off only")
    check(sum(v[1] for v in seq(a[old.TERM]) if v[0]==0xff)==off[1][1],"total wait must stay 100ms")
    kmd=old.pinned(old.GPU/'01-Adreno830/qcdxkm8750.sys',old.KMD)
    kind,limit,_=old.tag_info(kmd,old.TERM)
    check(kind==5 and 4+sum(len(v)+4 for v in off)<=limit,"termination size")

def render():
    base=old.pinned(r2.HERE/'Wake-r2.xml',R2)
    check(r2.build()[1]==base,"cannot reproduce baseline")
    trial=base.replace(PREV,TRIAL)
    verify(base,trial)
    script=old.pinned(r2.HERE/'Panel.ps1',R2_SCRIPT).decode('ascii')
    script=script.replace('Wake-r2','Wake-r3').replace('Original.xml','Wake-r2.xml')
    script=script.replace(R2.upper(),sha(trial).upper()).replace(old.ORIGINAL.upper(),R2.upper())
    script=script.replace("'Original'","'Wake-r2'").replace('Original already','Wake-r2 already').replace('Original _ROM','Wake-r2 _ROM')
    i,j=script.index('$delta ='),script.index('Test-DsiPlatform $class\n')
    quote=lambda block:'"'+block.decode().replace('\n',chr(96)+'n')+'"'
    script=script[:i]+'$oldBlock = '+quote(PREV)+'\n$newBlock = '+quote(TRIAL)+'\n'+(
        "if ($trial -cne $original.Replace($oldBlock,$newBlock)) { throw 'Only the term block may change' }\n")+script[j:]
    (HERE/'Wake-r2.xml').write_bytes(base)
    (HERE/'Wake-r3.xml').write_bytes(trial)
    (HERE/'Panel.ps1').write_bytes(script.encode('ascii'))
    diff="\n".join(difflib.unified_diff(base.decode().splitlines(),trial.decode().splitlines(),
                         'Wake-r2.xml','Wake-r3.xml',lineterm=''))+'\n'
    (HERE/'changes.diff').write_bytes(diff.encode())
    fixture=(r2.HERE/'test_panel.ps1').read_bytes().decode().replace('Wake-r2.xml','Wake-r3.xml').replace('Original.xml','Wake-r2.xml')
    (HERE/'test_panel.ps1').write_bytes(fixture.encode())
    print('r2:',sha(base),'r3:',sha(trial),'init:',sha(init_bytes(trial)), 'PS:',sha(script.encode()))
    print(diff)
if __name__=='__main__':
    render()
