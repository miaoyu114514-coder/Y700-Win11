"""Package only the named test artifacts, never helpers, secrets or any ESP image."""
from pathlib import Path
import hashlib,zipfile,shutil,re,sys
from cryptography import x509
from cryptography.hazmat.primitives import hashes
ROOT=Path(__file__).resolve().parents[2]
D=ROOT/'drivers'; WORK=ROOT/'out/drivers-work'; STAGE=WORK/'stage'
name=sys.argv[1] if len(sys.argv)>1 else 'Y700-P0-P1-v0.1.1'
if not re.fullmatch('[A-Za-z0-9_-]+[A-Za-z0-9_.-]*',name): raise SystemExit('Output folder name required')
OUT=ROOT/'out'/name
archive=OUT.parent/(name+'.zip')
if OUT.exists() or archive.exists(): raise SystemExit('Output exists. Use a new build name.')
files=['Y700Ctl.exe','Y700Check.exe','Y700-Test.cer','Boot/Y7Drivers.efi']
for m in ['Touch','Backlight']:
    files += [f'{m}/Y700{m}.sys',f'{m}/Y700{m}.inf',f'{m}/y700{m.lower()}.cat']
cert=x509.load_der_x509_certificate((STAGE/'Y700-Test.cer').read_bytes())
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
for f in files: assert (STAGE/f).is_file(),f
readme=(D/'TEST-GUIDE.md').read_text(encoding='utf-8-sig').replace('@CERT_HASH@',sha(STAGE/'Y700-Test.cer')).replace('@CERT_ID@',cert.fingerprint(hashes.SHA1()).hex().upper())
OUT.mkdir()
for f in files:
    dst=OUT/f; dst.parent.mkdir(exist_ok=True); shutil.copyfile(STAGE/f,dst)
for f in ['Test-Light.ps1','00-Check.cmd','Prepare-Boot.ps1']:
    (OUT/f).write_bytes((D/'tools'/f).read_text().replace('@EFI_HASH@',sha(STAGE/'Boot/Y7Drivers.efi')).replace('\n','\r\n').encode('ascii'))
shutil.copyfile(D/'NOTICE.txt',OUT/'NOTICE.txt')
(OUT/'README-先读.md').write_text(readme,encoding='utf-8-sig',newline='\r\n')
paths=sorted(f for f in OUT.rglob('*') if f.is_file())
manifest=OUT/'SHA256SUMS.txt'
manifest.write_text(''.join(f'{sha(f)}  {f.relative_to(OUT).as_posix()}\n' for f in paths),encoding='utf-8')
with zipfile.ZipFile(archive,'x',zipfile.ZIP_DEFLATED) as z:
    for f in paths+[manifest]: z.write(f,f.relative_to(OUT.parent))
with zipfile.ZipFile(archive) as z:
    assert z.testzip() is None and len(z.namelist())==len(paths)+1
    for f in paths: assert z.read(f.relative_to(OUT.parent).as_posix())==f.read_bytes()
print(archive,archive.stat().st_size,sha(archive))
