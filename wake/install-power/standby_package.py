import sys
import json
import zipfile
from types import SimpleNamespace
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import package as build
from cryptography import x509
from cryptography.hazmat.primitives import hashes
run=Path(sys.argv[3]).resolve()
if run.parent != build.w.resolve() or not run.name.startswith("standby-") or (run/"package.json").exists():
    raise RuntimeError("Expected a new, separate shared-rebuild directory")
build.w=run
build.stage=build.w/"stage"
build.layout={"PonW2":{"Pon":"Y7Pon"}}
args=SimpleNamespace(wdk=Path(sys.argv[1]),distro=sys.argv[2])
build.sign_family("PonW2",args)
cert=build.stage/"Y700-PonW2-Test.cer"
pem=build.w/"PonW2-public.pem"
driver=build.stage/"Pon/Y7Pon.sys"
inf=build.stage/"Pon/Y7Pon.inf"
cat=build.stage/"Pon/y7pon.cat"
build.verify_image(driver)
image=build.pefile.PE(str(driver))
# vhfkm.lib is statically linked. Verify the linked API symbols AND the one
# wake-only report descriptor, rather than expecting a vhf.sys import.
symbols=(run/"Y7Pon.map").read_text(errors="replace")
for symbol in ["VhfCreate","VhfStart","VhfReadReportSubmit","VhfDelete"]:
    assert any(symbol in line and "vhf" in line.lower().split()[-1] for line in symbols.splitlines() if line.strip()),symbol
assert driver.read_bytes().count(bytes.fromhex("05010980a1018501098315002501750195018102750795018103c0"))==1
assert any(i.name==b'PoSetSystemState' for e in image.DIRECTORY_ENTRY_IMPORT for i in e.imports)
image.close()
assert b'LowerFilters' in inf.read_bytes()
assert build.sha256(inf.read_bytes()).digest() in cat.read_bytes()
assert inf.read_bytes().count(b'ACPI')==1
assert b'ACPI\\Y7WK0002' in inf.read_bytes()
version=next(l.split(',')[-1] for l in inf.read_text().splitlines() if l.startswith('DriverVer='))
proof=(build.verify_signature(driver,pem,args.distro)+build.verify_signature(cat,pem,args.distro)+
       build.verify_signature(driver,pem,args.distro,cat))
(build.w/"signature.log").write_text(proof)
data={p.relative_to(build.stage).as_posix():p.read_bytes() for p in (driver,inf,cat,cert)}
manifest={k:build.hash_bytes(b) for k,b in data.items()}
data["SHA256SUMS.txt"]="".join(v+"  "+k+"\r\n" for k,v in sorted(manifest.items())).encode()
name="Y700-W2-Pon-"+version.replace('.','')+".zip"
path=build.w/name
with zipfile.ZipFile(path,"w",zipfile.ZIP_DEFLATED) as out:
    for k,v in data.items():out.writestr(k,v)
with zipfile.ZipFile(path) as z:
    assert len(z.namelist())==5 and not z.testzip() and all(z.read(k)==v for k,v in data.items())
info=dict(sha=build.hash_bytes(path.read_bytes()),name=name,version=version,
          thumbprint=x509.load_der_x509_certificate(cert.read_bytes()).fingerprint(hashes.SHA1()).hex().upper(),
          files=manifest)
(build.w/"package.json").write_text(json.dumps(info,indent=2)+"\n")
print(json.dumps(info))
