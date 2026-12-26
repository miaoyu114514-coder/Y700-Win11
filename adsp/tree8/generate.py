"""Generate .8 in isolation from the pinned .7 generator. No device operations."""
from pathlib import Path
from hashlib import sha256
import importlib.util
import difflib

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
V7=HERE.parent/'tree7'
OUT=ROOT/'out/adsp-work/TrEE-0008'
PKG=OUT/'driver'
REFERENCE=OUT/'reference'
BEFORE=b'for (ULONG iter = 0; iter < 2000; iter++)'
AFTER=b'for (ULONG iter = 0; iter < 10000; iter++)'
OLD_SRC='7d7e01c50996f2a5f73c413d84838d1e2e98bee2ed1a3d8557f8866b373581c7'
OLD_INF='a7d672e6130a06388c9cafff7f9353e9c4678b3b1e4d99fa6ec892dc50562fb9'


def check(ok, message):
    if not ok:
        raise ValueError(message)


def pinned(path, digest):
    raw=path.read_bytes()
    check(sha256(raw).hexdigest()==digest,'check source '+str(path))
    return raw


def successor(raw):
    check(raw.count(BEFORE)==1 and AFTER not in raw, 'interrupt loop not unique')
    check(raw.index(b'static BOOLEAN SmcQuirk(')<raw.index(BEFORE)<raw.index(b'static BOOLEAN WaitForWqCtx('),
          'not the continuation loop')
    check(raw.count(b'for (ULONG ms = 0; ms < 2000; ms++)')==1, 'WAITQ bound changed')
    check(raw.count(b'busyTry < 20;')==1 and raw.count(b'wqRound < 64;')==1,'outer limits changed')
    return raw.replace(BEFORE, AFTER)


def compare():
    before=pinned(REFERENCE/'Y700TrEE.c',OLD_SRC)
    after=(OUT/'Y700TrEE.c').read_bytes()
    check(after==successor(before),'source diff')
    inf=pinned(REFERENCE/'driver/Y700TrEE.inf',OLD_INF)
    check(inf.count(b'5392.042.0.7')==1,'version')
    check((PKG/'Y700TrEE.inf').read_bytes()==inf.replace(b'5392.042.0.7',b'5392.042.0.8'),'INF diff')
    return before,after


def generate():
    gen=V7/'generate.py'
    pinned(gen,'c016f4d34e5b2b99b3469b88a77b400d8c0fe58082f9c15650d31d8866a62ea2')
    spec=importlib.util.spec_from_file_location('tree7_gen',gen)
    v7=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(v7)
    v7.OUT=REFERENCE
    v7.PKG=REFERENCE/'driver'
    v7.generate()
    PKG.mkdir(exist_ok=True,parents=True)
    base=pinned(REFERENCE/'Y700TrEE.c',OLD_SRC)
    (OUT/'Y700TrEE.c').write_bytes(successor(base))
    prev=pinned(REFERENCE/'driver/Y700TrEE.inf',OLD_INF)
    (PKG/'Y700TrEE.inf').write_bytes(prev.replace(b'5392.042.0.7',b'5392.042.0.8'))
    before,after=compare()
    delta=''.join(difflib.unified_diff(before.decode().splitlines(True),after.decode().splitlines(True),
                                        '5392.42.0.7/Y700TrEE.c','5392.42.0.8/Y700TrEE.c'))
    (OUT/'changes.diff').write_text(delta,encoding='utf8',newline='\n')
    print(delta)
    check(sha256(after.replace(AFTER,BEFORE)).hexdigest()==OLD_SRC,'source round-trip')
    shim=pinned(V7/'compare.c','22105c88adf17da4953cca8e540b6d0f9f0330c8025ed4715942a37488903439')
    (OUT/'shim.h').write_bytes(shim[:shim.index(b'static void DoSmc64(')])
    inc=(REFERENCE/'new.inc').read_bytes()
    check(b'smc #0' not in inc and b'ZwWriteFile' not in inc,'mock includes actual device IO')
    check(inc[inc.index(b'static BOOLEAN SmcQuirk'):].strip() in base,'mismatched mock')
    (OUT/'new.inc').write_bytes(successor(inc))
    (OUT/'v7.inc').write_bytes(inc)
    print('Driver and host include verified. Only SmcQuirk loop limit and INF version changed.')


if __name__=='__main__':
    generate()
