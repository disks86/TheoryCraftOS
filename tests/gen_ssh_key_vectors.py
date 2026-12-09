#!/usr/bin/env python3
"""Writes tests/SshKeyVectors.inc: private key files of every kind SshPrivateKey reads (and some it must refuse), with the public key
blob each must give. Needs the PyPI packages cryptography and bcrypt (tests/sftp_live.sh's virtualenv has both):
    /tmp/tcos-sftp-live/venv/bin/python tests/gen_ssh_key_vectors.py > tests/SshKeyVectors.inc
The files in OpenSSH's format with aes256-ctr are written by the cryptography package itself; those with the other ciphers are put
together here from PROTOCOL.key (bcrypt_pbkdf for the key and IV, the cipher, the tag behind the encrypted string)."""
import base64, struct, sys, warnings
warnings.simplefilter("ignore")
import bcrypt
from cryptography.hazmat.primitives import serialization as ser, poly1305
from cryptography.hazmat.primitives.asymmetric import ed25519, rsa, ec, dsa
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

def sstr(b): return struct.pack(">I", len(b)) + b
def take(b, at):
    n = struct.unpack(">I", b[at:at + 4])[0]
    return b[at + 4:at + 4 + n], at + 4 + n

def unarmor(pem):
    lines = [l for l in pem.decode().splitlines() if l and not l.startswith("-----")]
    return base64.b64decode("".join(lines))
def armor(raw):
    b = base64.b64encode(raw).decode()
    return ("-----BEGIN OPENSSH PRIVATE KEY-----\n" + "\n".join(b[i:i + 70] for i in range(0, len(b), 70)) + "\n-----END OPENSSH PRIVATE KEY-----\n").encode()

def reencrypt(plain_pem, cipher, passphrase, rounds=4, salt=b"0123456789abcdef", derive=True):
    raw = unarmor(plain_pem)
    assert raw.startswith(b"openssh-key-v1\0")
    at = 15
    c, at = take(raw, at); k, at = take(raw, at); o, at = take(raw, at)
    assert c == b"none" and struct.unpack(">I", raw[at:at + 4])[0] == 1
    at += 4
    pub, at = take(raw, at); priv, at = take(raw, at)
    # the private section without its padding: two check numbers, the type, the type's fields, the comment
    p = 8
    kind, p = take(priv, p)
    for _ in range({b"ssh-ed25519": 2, b"ssh-rsa": 6}.get(kind, 3)): _, p = take(priv, p)
    _, p = take(priv, p)
    body = priv[:p]
    spec = {"aes256-ctr": (32, 16, 16), "aes192-ctr": (24, 16, 16), "aes128-ctr": (16, 16, 16), "aes256-cbc": (32, 16, 16), "aes192-cbc": (24, 16, 16),
            "aes128-cbc": (16, 16, 16), "aes256-gcm@openssh.com": (32, 12, 16), "aes128-gcm@openssh.com": (16, 12, 16),
            "chacha20-poly1305@openssh.com": (64, 0, 8), "3des-cbc": (24, 8, 8)}[cipher]
    pad = 0
    while len(body) % spec[2]: pad += 1; body += bytes([pad])
    material = bcrypt.kdf(passphrase, salt, spec[0] + spec[1], rounds if derive else 1, ignore_few_rounds=True)
    key, iv = material[:spec[0]], material[spec[0]:]
    tag = b""
    if cipher.endswith("-ctr"):
        e = Cipher(algorithms.AES(key), modes.CTR(iv)).encryptor(); ct = e.update(body) + e.finalize()
    elif cipher.startswith("aes") and cipher.endswith("-cbc"):
        e = Cipher(algorithms.AES(key), modes.CBC(iv)).encryptor(); ct = e.update(body) + e.finalize()
    elif "gcm" in cipher:
        out = AESGCM(key).encrypt(iv, body, None); ct, tag = out[:-16], out[-16:]
    elif cipher.startswith("chacha20"):
        main = key[:32]
        e = Cipher(algorithms.ChaCha20(main, bytes(16)), None).encryptor(); poly_key = e.update(bytes(32))
        e = Cipher(algorithms.ChaCha20(main, struct.pack("<I", 1) + bytes(12)), None).encryptor(); ct = e.update(body)
        tag = poly1305.Poly1305.generate_tag(poly_key, ct)
    else:   # a cipher that is not read: the bytes do not matter
        ct = body
    out = b"openssh-key-v1\0" + sstr(cipher.encode()) + sstr(b"bcrypt") + sstr(sstr(salt) + struct.pack(">I", rounds)) + struct.pack(">I", 1) + sstr(pub) + sstr(ct) + tag
    return armor(out)

def pub_blob(key):
    line = key.public_key().public_bytes(ser.Encoding.OpenSSH, ser.PublicFormat.OpenSSH)
    return base64.b64decode(line.split()[1])
def openssh(key, password=None, rounds=4):
    enc = ser.NoEncryption() if password is None else ser.PrivateFormat.OpenSSH.encryption_builder().kdf_rounds(rounds).build(password)
    return key.private_bytes(ser.Encoding.PEM, ser.PrivateFormat.OpenSSH, enc)
def pem(key, fmt, password=None):
    return key.private_bytes(ser.Encoding.PEM, fmt, ser.NoEncryption() if password is None else ser.BestAvailableEncryption(password))

ed = ed25519.Ed25519PrivateKey.generate()
r2048 = rsa.generate_private_key(65537, 2048)
r1024 = rsa.generate_private_key(65537, 1024)
r3072 = rsa.generate_private_key(3, 3072)
p256, p384, p521 = (ec.generate_private_key(c) for c in (ec.SECP256R1(), ec.SECP384R1(), ec.SECP521R1()))
k1 = ec.generate_private_key(ec.SECP256K1())
dsa_key = dsa.generate_private_key(2048)
T, P8, SSL = ser.PrivateFormat.TraditionalOpenSSL, ser.PrivateFormat.PKCS8, ser.PrivateFormat.TraditionalOpenSSL

# name, file, passphrase, status, algorithm, bits, public blob
V = []
def add(name, data, passphrase, status, key=None, algorithm="", bits=0): V.append((name, data, passphrase, status, algorithm, bits, pub_blob(key) if key is not None and status == "Ok" else b""))
add("ed25519 openssh", openssh(ed), b"", "Ok", ed, "ssh-ed25519", 256)
add("ed25519 openssh aes256-ctr", openssh(ed, b"correct horse"), b"correct horse", "Ok", ed, "ssh-ed25519", 256)
add("ed25519 openssh aes256-ctr no passphrase", openssh(ed, b"correct horse"), b"", "LoginRequired")
add("ed25519 openssh aes256-ctr wrong passphrase", openssh(ed, b"correct horse"), b"battery staple", "LoginFailed")
for cipher in ("aes256-ctr", "aes192-ctr", "aes128-ctr", "aes256-cbc", "aes192-cbc", "aes128-cbc", "aes256-gcm@openssh.com", "aes128-gcm@openssh.com", "chacha20-poly1305@openssh.com"):
    add("ed25519 " + cipher, reencrypt(openssh(ed), cipher, b"tr0ub4dor&3"), b"tr0ub4dor&3", "Ok", ed, "ssh-ed25519", 256)
    add("ed25519 " + cipher + " wrong passphrase", reencrypt(openssh(ed), cipher, b"tr0ub4dor&3"), b"Tr0ub4dor&3", "LoginFailed")
add("rsa2048 chacha20", reencrypt(openssh(r2048), "chacha20-poly1305@openssh.com", b"pw"), b"pw", "Ok", r2048, "ssh-rsa", 2048)
add("p384 aes256-gcm", reencrypt(openssh(p384), "aes256-gcm@openssh.com", b"pw"), b"pw", "Ok", p384, "ecdsa-sha2-nistp384", 384)
add("ed25519 3des-cbc", reencrypt(openssh(ed), "3des-cbc", b"pw"), b"pw", "Unsupported")
add("ed25519 too many rounds", reencrypt(openssh(ed), "aes256-ctr", b"pw", rounds=200000, derive=False), b"pw", "Unsupported")
add("rsa2048 openssh", openssh(r2048), b"", "Ok", r2048, "ssh-rsa", 2048)
add("rsa2048 openssh encrypted", openssh(r2048, b"pw", 16), b"pw", "Ok", r2048, "ssh-rsa", 2048)
add("rsa2048 pkcs1", pem(r2048, T), b"", "Ok", r2048, "ssh-rsa", 2048)
add("rsa2048 pkcs8", pem(r2048, P8), b"", "Ok", r2048, "ssh-rsa", 2048)
add("rsa1024 openssh", openssh(r1024), b"", "Ok", r1024, "ssh-rsa", 1024)
add("rsa3072 e=3 openssh", openssh(r3072), b"", "Ok", r3072, "ssh-rsa", 3072)
add("p256 openssh", openssh(p256), b"", "Ok", p256, "ecdsa-sha2-nistp256", 256)
add("p384 openssh", openssh(p384), b"", "Ok", p384, "ecdsa-sha2-nistp384", 384)
add("p521 openssh", openssh(p521), b"", "Ok", p521, "ecdsa-sha2-nistp521", 521)
add("p256 sec1", pem(p256, T), b"", "Ok", p256, "ecdsa-sha2-nistp256", 256)
add("p384 pkcs8", pem(p384, P8), b"", "Ok", p384, "ecdsa-sha2-nistp384", 384)
add("p521 sec1", pem(p521, T), b"", "Ok", p521, "ecdsa-sha2-nistp521", 521)
add("ed25519 pkcs8", pem(ed, P8), b"", "Ok", ed, "ssh-ed25519", 256)
add("secp256k1 sec1 (no SSH name)", pem(k1, T), b"", "Unsupported")
add("rsa legacy encrypted pem", pem(r2048, T, b"pw"), b"pw", "Unsupported")
add("rsa pkcs8 encrypted", pem(r2048, P8, b"pw"), b"pw", "Unsupported")
add("dsa pem", pem(dsa_key, T), b"", "Unsupported")
add("dsa pkcs8", pem(dsa_key, P8), b"", "Unsupported")
add("ed25519 openssh, CRLF line ends", openssh(ed).replace(b"\n", b"\r\n"), b"", "Ok", ed, "ssh-ed25519", 256)
add("ed25519 openssh, text around it", b"# my key\n\n" + openssh(ed) + b"\ntrailing words\n", b"", "Ok", ed, "ssh-ed25519", 256)
add("a public key line", ed.public_key().public_bytes(ser.Encoding.OpenSSH, ser.PublicFormat.OpenSSH), b"", "Corrupt")
add("a certificate block", b"-----BEGIN CERTIFICATE-----\nAAAA\n-----END CERTIFICATE-----\n", b"", "Corrupt")
add("putty", b"PuTTY-User-Key-File-3: ssh-ed25519\nEncryption: none\n", b"", "Unsupported")
add("empty", b"", b"", "Corrupt")

def cstr(b):
    out = []
    for i in range(0, len(b), 100):
        chunk = b[i:i + 100]
        out.append('"' + "".join(chr(c) if 32 <= c < 127 and chr(c) not in '"\\?' else "\\%03o" % c for c in chunk) + '"')
    return "\n     ".join(out) if out else '""'
print("// Generated by tests/gen_ssh_key_vectors.py (freshly made throwaway keys): key files and what SshPrivateKey::parse must make of them.")
print("struct SshKeyVector { const char* name; const char* file; uint32_t file_size; const char* passphrase; filesystem::Status status; const char* algorithm; uint32_t bits; const char* public_blob; uint32_t public_size; };")
print("static const SshKeyVector kSshKeyVectors[] = {")
for name, data, passphrase, status, algorithm, bits, blob in V:
    print('    {"%s",\n     %s, %d,\n     %s, filesystem::Status::%s, "%s", %d,\n     %s, %d},' % (name, cstr(data), len(data), cstr(passphrase), status, algorithm, bits, cstr(blob), len(blob)))
print("};")
