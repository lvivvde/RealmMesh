import ipaddress
import secrets
import ssl
import subprocess


def openssl(*args, request=None):
    return subprocess.run(["openssl", *args], input=request, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, check=True, timeout=15).stdout


class EtcdTls:
    def __init__(self, root):
        self.root = root / "tls"
        self.root.mkdir(mode=0o700)
        for name in ("client-ca", "peer-ca"):
            openssl("req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                    "-nodes", "-days", "1", "-subj", f"/CN={name}",
                    "-addext", "basicConstraints=critical,CA:TRUE",
                    "-addext", "keyUsage=critical,keyCertSign,cRLSign",
                    "-keyout", self.root / f"{name}.key", "-out", self.root / f"{name}.crt")
        self.issue(self.root, "client", "client-ca", "clientAuth")
        self.env = {
            "REALMMESH_ETCD_CA_FILE": str(self.root / "client-ca.crt"),
            "REALMMESH_ETCD_CERTIFICATE_FILE": str(self.root / "client.crt"),
            "REALMMESH_ETCD_PRIVATE_KEY_FILE": str(self.root / "client.key"),
        }
        self.context = ssl.create_default_context(cafile=self.env["REALMMESH_ETCD_CA_FILE"])
        self.context.load_cert_chain(self.env["REALMMESH_ETCD_CERTIFICATE_FILE"],
                                     self.env["REALMMESH_ETCD_PRIVATE_KEY_FILE"])

    def issue(self, folder, name, issuer, usage, address=None):
        subject = "/O=RealmMesh" if usage == "clientAuth" else f"/CN={name}"
        request = openssl("req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                          "-nodes", "-subj", subject, "-keyout", folder / f"{name}.key")
        extensions = folder / f"{name}.ext"
        extensions.write_text(
            "basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n"
            f"extendedKeyUsage={usage}\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid\n"
            + (f"subjectAltName=IP:{ipaddress.ip_address(address)}\n" if address else ""))
        openssl("x509", "-req", "-days", "1", "-in", "-", "-extfile", extensions,
                "-CA", self.root / f"{issuer}.crt", "-CAkey", self.root / f"{issuer}.key",
                "-set_serial", str(secrets.randbits(128) + 1),
                "-out", folder / f"{name}.crt", request=request)

    def voter(self, name, address, peer_address):
        folder = self.root / name
        folder.mkdir(mode=0o700)
        for ca in ("client-ca.crt", "peer-ca.crt"):
            (folder / ca).write_bytes((self.root / ca).read_bytes())
        self.issue(folder, "server", "client-ca", "serverAuth,clientAuth", address)
        self.issue(folder, "peer", "peer-ca", "serverAuth,clientAuth", peer_address)
        return folder
