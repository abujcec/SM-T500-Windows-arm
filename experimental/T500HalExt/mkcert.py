# Certificado de prueba para la extensión del HAL: firma de código + EKU de extensión del HAL
# (1.3.6.1.4.1.311.61.5.1), válido desde 2020 (el reloj del firmware puede ir por detrás).
import datetime, sys
from cryptography import x509
from cryptography.x509.oid import NameOID, ExtendedKeyUsageOID, ObjectIdentifier
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
out = sys.argv[1]
k = rsa.generate_private_key(public_exponent=65537, key_size=2048)
n = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "SM-T500 HAL Extension Test (2020)")])
c = (x509.CertificateBuilder().subject_name(n).issuer_name(n).public_key(k.public_key())
     .serial_number(x509.random_serial_number())
     .not_valid_before(datetime.datetime(2020, 1, 1)).not_valid_after(datetime.datetime(2040, 1, 1))
     .add_extension(x509.KeyUsage(True, False, False, False, False, False, False, False, False), True)
     .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.CODE_SIGNING, ObjectIdentifier("1.3.6.1.4.1.311.61.5.1")]), False)
     .add_extension(x509.BasicConstraints(False, None), True)
     .sign(k, hashes.SHA256()))
open(out + ".key", "wb").write(k.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.TraditionalOpenSSL, serialization.NoEncryption()))
open(out + ".crt", "wb").write(c.public_bytes(serialization.Encoding.PEM))
