"""Offline R4 generator. No device I/O or driver patching."""
from pathlib import Path
import sys
import difflib
import argparse
import zipfile

from platform_401 import audit
HERE = Path(__file__).resolve().parent
R3_DIR = HERE.parent/'r3'
sys.path.insert(0,str(R3_DIR))
import build_r3 as prev
from build_r3 import check, sha, old, init_bytes, field

R3 = 'f5a0ec98a084649e33a27246732bbbf85b7189308b21a6523411001e7f46bc9f'
SCRIPT = 'a8bb58f95a1f849f7c40535ee34e95c9a035cc35490f460ce50916a7a2f08e42'
MOCK = '5188d7fcdf6e88da28b0c83e707cdb3998641b54028ce95fa6230920862d6971'
INIT_HASH = 'b09616141854bcecd50431488bcfa3d5871db1f76de5fa90a0e73be38bbc7623'
ANCHOR = b'<DSIInitSequence>'
DELTA = b'<DSILP11AtInit>1</DSILP11AtInit>\n<DSIInitMasterTime>12</DSIInitMasterTime>\n'


def validate(base, trial):
    check(sha(base)==R3 and base.count(ANCHOR)==1,'require exact r3')
    check(trial==base.replace(ANCHOR, DELTA+ANCHOR),'only the two controller settings may change')
    stock=old.pinned(old.HERE/'Original.xml',old.ORIGINAL)
    init=init_bytes(trial)
    check(len(init)==527 and sha(init)==INIT_HASH and init==init_bytes(stock)==init_bytes(base),
          'require factory Windows DSIInitSequence')
    a,b = field(base.decode('ascii')),field(trial.decode('ascii'))
    check(b=={**a, 'DSILP11AtInit':'1', 'DSIInitMasterTime':'12'},'unexpected fields')
    check(2*(len(trial)+1)<=4096,'one page with Unicode terminating NUL')
    check(prev.TRIAL in trial and old.RETRY not in b,'no other experiment')


def build():
    audit()
    r2 = prev.r2.build()[1]
    base=old.pinned(R3_DIR/'Wake-r3.xml',R3)
    prev.verify(r2,base)
    trial=base.replace(ANCHOR,DELTA+ANCHOR)
    validate(base,trial)
    return base,trial


def render():
    base,trial = build()
    script=old.pinned(R3_DIR/'Panel.ps1',SCRIPT).decode('ascii')
    script=script.replace('Wake-r3','Wake-r4').replace('Wake-r2','Wake-r3')
    script=script.replace(R3.upper(),sha(trial).upper()).replace(prev.R2.upper(),R3.upper())
    i=script.index('$oldBlock =')
    j=script.index('Test-DsiPlatform $class\n',i)
    delta=DELTA.decode().replace('\n',chr(96)+'n')
    script=script[:i]+('$delta = "'+delta+'"\n'+
            "$anchor = '<DSIInitSequence>'\n"+
            "if ($trial -cne $original.Replace($anchor, $delta+$anchor)) { throw 'R4 delta mismatch' }\n")+script[j:]
    fixture=old.pinned(R3_DIR/'test_panel.ps1',MOCK).decode('ascii')
    fixture=fixture.replace('Wake-r3.xml','Wake-r4.xml').replace('Wake-r2.xml','Wake-r3.xml')
    patch='\n'.join(difflib.unified_diff(base.decode().splitlines(),trial.decode().splitlines(),
                       'Wake-r3.xml','Wake-r4.xml',lineterm=''))+'\n'
    for name,data in [('Wake-r3.xml',base),('Wake-r4.xml',trial),('changes.diff',patch.encode()),
                      ('Panel.ps1',script.encode()),('test_panel.ps1',fixture.encode())]:
        (HERE/name).write_bytes(data)
        print(name,len(data),sha(data))
    print('DSIInitSequence',len(init_bytes(trial)),sha(init_bytes(trial)))
    print(patch)


def package():
    dest=old.OUT/'Y700-AuxOS-DSI-Wake-401-r4.zip'
    with zipfile.ZipFile(dest,'w',zipfile.ZIP_DEFLATED) as archive:
        for name in ['Panel.ps1','Wake-r3.xml','Wake-r4.xml','changes.diff','README.md','trace_resume.py']:
            archive.write(HERE/name,name)
        archive.write(HERE.parent/'decode_dsi.py','decode_dsi.py')
    with zipfile.ZipFile(dest) as archive:
        check(archive.testzip() is None,'ZIP integrity')
        validate(archive.read('Wake-r3.xml'),archive.read('Wake-r4.xml'))
    print(dest,sha(dest.read_bytes()))


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('--pack',action='store_true')
    args=parser.parse_args()
    render()
    if args.pack:
        package()
