"""Sign Y700Wifi.sys, Y700Wifi.cat, and Y700WifiCtl.exe using a persistent local test certificate."""
from pathlib import Path
from datetime import datetime, timezone, timedelta
import shutil, subprocess, os, sys
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.hazmat.primitives.serialization import pkcs12
from cryptography.x509.oid import NameOID, ExtendedKeyUsageOID

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT / "out/wifi-work"
STAGE = WORK / "stage"
WDIR = STAGE / "Wifi"

base = Path(os.getenv("Y700_KITS", Path.home() / ".nuget/y700-wdk-26100"))
signtool = base / "arm/c/bin/10.0.26100.0/x64/signtool.exe"
inf2cat = base / "arm/c/bin/10.0.26100.0/x86/Inf2Cat.exe"
infverif = base / "host/c/tools/10.0.26100.0/x64/infverif.exe"

PFX_PATH = WORK / "Y700Wifi-Test.pfx"
CER_PATH = WORK / "Y700Wifi-Test.cer"
PEM_PATH = WORK / "Y700Wifi-Test.pem"
PFX_PASS = os.environ['Y700_SIGN_PASSWORD']


def invoke(*args):
    res = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = res.stdout.decode(errors="replace").strip()
    if out:
        print(out)
    if res.returncode:
        sys.exit(f"{Path(args[0]).name} failed, rc={res.returncode}")


def ensure_cert():
    if PFX_PATH.is_file() and CER_PATH.is_file() and PEM_PATH.is_file():
        cert = x509.load_der_x509_certificate(CER_PATH.read_bytes())
        print("Reusing persistent Wi-Fi test cert SHA256:", cert.fingerprint(hashes.SHA256()).hex())
        return
    key = rsa.generate_private_key(public_exponent=65537, key_size=3072)
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "TB322FU Y700 Wi-Fi Local Test")])
    now = datetime.now(timezone.utc)
    cert = (
        x509.CertificateBuilder()
        .subject_name(name)
        .issuer_name(name)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - timedelta(days=1))
        .not_valid_after(now + timedelta(days=365))
        .add_extension(x509.BasicConstraints(ca=False, path_length=None), True)
        .add_extension(x509.KeyUsage(True, False, False, False, False, False, False, False, False), True)
        .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.CODE_SIGNING]), False)
        .sign(key, hashes.SHA256())
    )
    CER_PATH.write_bytes(cert.public_bytes(serialization.Encoding.DER))
    PEM_PATH.write_bytes(cert.public_bytes(serialization.Encoding.PEM))
    PFX_PATH.write_bytes(
        pkcs12.serialize_key_and_certificates(
            b"Y700Wifi", key, cert, None, serialization.BestAvailableEncryption(PFX_PASS.encode())
        )
    )
    print("Created persistent Wi-Fi test cert SHA256:", cert.fingerprint(hashes.SHA256()).hex())


def main():
    WDIR.mkdir(parents=True, exist_ok=True)
    inf_src = ROOT / "wifi/Y700Wifi.inf"
    inf_dst = WDIR / "Y700Wifi.inf"
    inf_dst.write_bytes(inf_src.read_text(encoding="ascii").replace("\r\n", "\n").replace("\n", "\r\n").encode("ascii"))

    invoke(infverif, "/w", "/v", inf_dst)
    ensure_cert()
    shutil.copyfile(CER_PATH, STAGE / "Y700Wifi-Test.cer")

    def sign(file_path):
        invoke(signtool, "sign", "/fd", "sha256", "/f", PFX_PATH, "/p", PFX_PASS, file_path)

    sign(WDIR / "Y700Wifi.sys")
    invoke(inf2cat, f"/driver:{WDIR}", "/os:10_GE_ARM64")
    sign(WDIR / "y700wifi.cat")
    sign(STAGE / "Y700WifiCtl.exe")
    print("Signed Y700Wifi stage successfully:", STAGE)


if __name__ == "__main__":
    main()
