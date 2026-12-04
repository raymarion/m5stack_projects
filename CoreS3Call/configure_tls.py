#!/usr/bin/env python3
"""Create a private development CA and a server certificate for a fixed CoreS3 IP."""

import argparse
from ipaddress import IPv4Address
import os
from pathlib import Path
import subprocess


def openssl(*args, cwd):
    subprocess.run(["openssl", *args], cwd=cwd, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("ip", type=IPv4Address, help="CoreS3's reserved LAN address")
    parser.add_argument("--sketch", type=Path, default=Path(__file__).resolve().parent)
    args = parser.parse_args()
    sketch = args.sketch.resolve()
    root = sketch / "tls"
    root.mkdir(mode=0o700, parents=True, exist_ok=True)
    os.umask(0o077)
    (root / "ca.cnf").write_text("""[req]
distinguished_name=dn
prompt=no
x509_extensions=ca
[dn]
CN=DeskPet CoreS3 local call CA
[ca]
basicConstraints=critical,CA:TRUE,pathlen:0
keyUsage=critical,keyCertSign,cRLSign
subjectKeyIdentifier=hash
""")
    if not (root / "ca.pem").exists():
        openssl("req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1",
                "-nodes", "-sha256", "-days", "825", "-config", "ca.cnf",
                "-keyout", "ca.key", "-out", "ca.pem", cwd=root)
    (root / "server.ext").write_text(f"""basicConstraints=critical,CA:FALSE
keyUsage=critical,digitalSignature
extendedKeyUsage=serverAuth
subjectAltName=IP:{args.ip}
authorityKeyIdentifier=keyid
""")
    openssl("req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1",
            "-nodes", "-subj", f"/CN={args.ip}", "-keyout", "server.key", "-out", "server.csr", cwd=root)
    openssl("x509", "-req", "-in", "server.csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-CAcreateserial",
            "-days", "180", "-sha256", "-extfile", "server.ext", "-out", "server.pem", cwd=root)
    openssl("verify", "-CAfile", "ca.pem", "-purpose", "sslserver", "server.pem", cwd=root)
    openssl("x509", "-in", "ca.pem", "-outform", "DER", "-out", "phone-ca.cer", cwd=root)
    header = ["#pragma once"]
    for name, filename in (("Certificate", "server.pem"), ("Key", "server.key")):
        pem = (root / filename).read_text()
        header.append(f'constexpr char kCall{name}[] = R"PEM({pem})PEM";')
    (sketch / "TLSCredentials.h").write_text("\n".join(header) + "\n")
    print(f"Phone CA certificate: {root / 'phone-ca.cer'}")


if __name__ == "__main__":
    main()
