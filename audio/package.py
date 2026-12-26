from pathlib import Path
import hashlib,zipfile,re
root=Path(__file__).resolve().parents[1]
w=root/'out/audio-work'
a=root/'audio'
t=w/'tablet'
dest=root/'out/Y700-Stereo-v0.1.1.4-test.zip'
files={}
remote=(t/'hash-final.txt').read_text(encoding='utf-8-sig')
for file in (w/'stage').rglob('*'):
    if not file.is_file():continue
    if file.suffix.lower() not in ('.sys','.cat','.inf','.exe','.cer'):raise ValueError(file)
    data=file.read_bytes()
    if f'{hashlib.sha256(data).hexdigest().upper()} {file.name}' not in remote:raise ValueError('Hash mismatch '+file.name)
    files[file.relative_to(w/'stage').as_posix()]=data
if len(files)!=12:raise ValueError('Wrong package count')
files['Tablet.ps1']=(a/'Tablet.ps1').read_bytes()
assert hashlib.sha256(files['Tablet.ps1']).hexdigest().upper() in (t/'final-verified.txt').read_text(encoding='utf-8-sig')
for path in ['README.md','LICENSE','vendor/LICENSE','vendor/LICENSE-Microsoft','vendor/UPSTREAM','vendor/UPSTREAM-Wifi']:
    files[path]=(a/path).read_bytes()
files['vendor/LICENSE-GLINK']=(root/'battery/vendor/LICENSE').read_bytes()
report=(t/'实机验证.md').read_text(encoding='utf-8-sig').replace('../../../audio/README.md','../README.md')
files['records/实机验证.md']=report.encode()
for path in re.findall(r'\]\(([^()]+\.txt)\)',report):files['records/'+path]=(t/path).read_bytes()
files['tests.log']=(w/'tests.log').read_bytes()
files['SHA256.txt']=''.join(f'{hashlib.sha256(data).hexdigest()}  {name}\r\n' for name,data in sorted(files.items())).encode()
with zipfile.ZipFile(dest,'x',compression=zipfile.ZIP_DEFLATED) as z:
    for name,data in sorted(files.items()):z.writestr(name,data)
with zipfile.ZipFile(dest) as z:
    assert z.testzip() is None and len(z.namelist())==len(files)
    assert all(z.read(f)==v for f,v in files.items())
print(dest, len(files), hashlib.sha256(dest.read_bytes()).hexdigest())
