"""Local-only per-build code signing. No changes to the host certificate stores."""
from pathlib import Path
from datetime import datetime, timezone, timedelta
import subprocess, tempfile, secrets, os, sys
from cryptography import x509
from cryptography.hazmat.primitives import hashes,serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.hazmat.primitives.serialization import pkcs12
from cryptography.x509.oid import NameOID,ExtendedKeyUsageOID
ROOT=Path(__file__).resolve().parents[1]
ROOT_DEVICE='root' in sys.argv[1:]
WORK=ROOT/('out/battery-root-work' if ROOT_DEVICE else 'out/battery-work')
OUT=WORK/'stage'
base=Path(os.getenv('Y700_KITS', Path.home()/'.nuget/y700-wdk-26100'))
signtool=base/'arm/c/bin/10.0.26100.0/x64/signtool.exe'
cat=base/'arm/c/bin/10.0.26100.0/x86/Inf2Cat.exe'
verif=base/'host/c/tools/10.0.26100.0/x64/infverif.exe'

def invoke(*args):
    result=subprocess.run(args,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
    print(result.stdout.decode(errors='replace').strip())
    if result.returncode: sys.exit(f'{Path(args[0]).name} failed, rc={result.returncode}')

def main():
    (OUT/'Battery/Y700Battery.inf').write_bytes((ROOT/'battery/Y700Battery.inf').read_text().replace('\n','\r\n').encode('ascii'))
    if ROOT_DEVICE:
        path=OUT/'Battery/Y700Battery.inf'
        inf=path.read_text().replace(r'ACPI\YLEN7004',r'ROOT\Y700BATTERY').replace('0.1.0.1','0.2.0.2')
        inf=inf.replace('AddService=Y700Battery,','AddService=Y700BatteryRoot,').replace('KmdfService=Y700Battery,','KmdfService=Y700BatteryRoot,')
        path.write_bytes(inf.replace('\n','\r\n').encode('ascii'))
    dirs=[OUT/'Battery']
    invoke(verif,'/w','/v',*[d/f'Y700{d.name}.inf' for d in dirs])
    key=rsa.generate_private_key(public_exponent=65537,key_size=3072)
    name=x509.Name([x509.NameAttribute(NameOID.COMMON_NAME,'TB322FU Battery Local Driver Test')])
    now=datetime.now(timezone.utc)
    cert=(x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(key.public_key())
          .serial_number(x509.random_serial_number()).not_valid_before(now-timedelta(days=1)).not_valid_after(now+timedelta(days=180))
          .add_extension(x509.BasicConstraints(ca=False,path_length=None),True)
          .add_extension(x509.KeyUsage(True,False,False,False,False,False,False,False,False),True)
          .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.CODE_SIGNING]),False).sign(key,hashes.SHA256()))
    (OUT/'Y700-Test.cer').write_bytes(cert.public_bytes(serialization.Encoding.DER))
    (WORK/'test.pem').write_bytes(cert.public_bytes(serialization.Encoding.PEM))
    print('Local test certificate SHA256',cert.fingerprint(hashes.SHA256()).hex())
    with tempfile.TemporaryDirectory(prefix='y7-sign-') as tmp:
        path=Path(tmp)/'signing.pfx'; password=secrets.token_hex(24)
        path.write_bytes(pkcs12.serialize_key_and_certificates(b'Y700-pilot',key,cert,None,serialization.BestAvailableEncryption(password.encode())))
        def sign(file): invoke(signtool,'sign','/fd','sha256','/f',path,'/p',password,file)
        for d in dirs:
            sign(d/f'Y700{d.name}.sys')
            invoke(cat,f'/driver:{d}','/os:10_GE_ARM64')
            sign(d/f'y700{d.name.lower()}.cat')
        sign(OUT/'Y700BatteryCheck.exe')
        if ROOT_DEVICE: sign(OUT/'RegisterBattery.exe')
if __name__=='__main__': main()
