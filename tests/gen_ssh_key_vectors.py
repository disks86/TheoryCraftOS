#!/usr/bin/env python3
"""Writes tests/SshKeyVectors.inc: private key files of every kind SshPrivateKey reads (and some it must refuse), with the public key
blob each must give. Needs the PyPI packages cryptography and bcrypt (tests/sftp_live.sh's virtualenv has both):
    /tmp/tcos-sftp-live/venv/bin/python tests/gen_ssh_key_vectors.py > tests/SshKeyVectors.inc
The files in OpenSSH's format with aes256-ctr are written by the cryptography package itself; those with the other ciphers are put
together here from PROTOCOL.key (bcrypt_pbkdf for the key and IV, the cipher, the tag behind the encrypted string). The encrypted PEM
and PKCS #8 files are written by the openssl command (3.x, with its legacy provider for single DES), one by the cryptography package.
DSA and security key files in OpenSSH's format, the agent forms, the certificates of key types the cryptography package does not sign
(ssh-dss, sk-...) and PuTTY's .ppk files are put together here from PROTOCOL.key, PROTOCOL.certkeys, PROTOCOL.u2f and appendix C of the
PuTTY manual ("PPK file format"), with Argon2 from the cryptography package: there is no puttygen or ssh-keygen on the machine these
were made on, so no other implementation has read the .ppk files.
Also writes the tables kSshAgentVectors (each key in the agent protocol's form), kSshCertVectors (certificates) and kSshSkVectors."""
import base64, hashlib, hmac, os, struct, subprocess, sys, tempfile, warnings
warnings.simplefilter("ignore")
import bcrypt
from cryptography.hazmat.primitives import serialization as ser, poly1305
from cryptography.hazmat.primitives.asymmetric import ed25519, rsa, ec, dsa
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import padding as apad, utils as autils
from cryptography.hazmat.primitives.kdf.argon2 import Argon2id, Argon2i, Argon2d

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
    if kind.startswith(b"sk-"):
        for _ in range(2 if b"ed25519" in kind else 3): _, p = take(priv, p)
        p += 1
        for _ in range(2): _, p = take(priv, p)
    else:
        for _ in range({b"ssh-ed25519": 2, b"ssh-rsa": 6, b"ssh-dss": 5}.get(kind, 3)): _, p = take(priv, p)
    _, p = take(priv, p)
    body = priv[:p]
    spec = {"aes256-ctr": (32, 16, 16), "aes192-ctr": (24, 16, 16), "aes128-ctr": (16, 16, 16), "aes256-cbc": (32, 16, 16), "aes192-cbc": (24, 16, 16),
            "aes128-cbc": (16, 16, 16), "aes256-gcm@openssh.com": (32, 12, 16), "aes128-gcm@openssh.com": (16, 12, 16),
            "chacha20-poly1305@openssh.com": (64, 0, 8), "3des-cbc": (24, 8, 8), "blowfish-cbc": (16, 8, 8)}[cipher]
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
    elif cipher == "3des-cbc":
        from cryptography.hazmat.decrepit.ciphers.algorithms import TripleDES
        e = Cipher(TripleDES(key), modes.CBC(iv)).encryptor(); ct = e.update(body) + e.finalize()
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

def mp(n):
    b = n.to_bytes((n.bit_length() + 7) // 8, "big") if n else b""
    return sstr((b"\0" if b and b[0] & 0x80 else b"") + b)
def raw_openssh(pub, private_fields, comment=b"made@here", check=b"\x12\x34\x56\x78"):
    """An unencrypted openssh-key-v1 file from a public key blob and the key in its private (agent) form."""
    body = check + check + private_fields + sstr(comment)
    pad = 0
    while len(body) % 8: pad += 1; body += bytes([pad])
    return armor(b"openssh-key-v1\0" + sstr(b"none") + sstr(b"none") + sstr(b"") + struct.pack(">I", 1) + sstr(pub) + sstr(body))

# ---- every key's numbers: the public blob, the private fields behind the type name (agent form), the fields of a certificate form
def numbers(key):
    if isinstance(key, ed25519.Ed25519PrivateKey):
        seed = key.private_bytes(ser.Encoding.Raw, ser.PrivateFormat.Raw, ser.NoEncryption()); pk = key.public_key().public_bytes(ser.Encoding.Raw, ser.PublicFormat.Raw)
        return b"ssh-ed25519", sstr(pk), sstr(pk) + sstr(seed + pk), sstr(pk) + sstr(seed + pk)
    if isinstance(key, rsa.RSAPrivateKey):
        n = key.private_numbers(); pub = n.public_numbers
        tail = mp(n.d) + mp(n.iqmp) + mp(n.p) + mp(n.q)
        return b"ssh-rsa", mp(pub.e) + mp(pub.n), mp(pub.n) + mp(pub.e) + tail, tail
    if isinstance(key, dsa.DSAPrivateKey):
        n = key.private_numbers(); pub = n.public_numbers; par = pub.parameter_numbers
        fields = mp(par.p) + mp(par.q) + mp(par.g) + mp(pub.y)
        return b"ssh-dss", fields, fields + mp(n.x), mp(n.x)
    n = key.private_numbers(); size = key.curve.key_size
    name = {256: b"nistp256", 384: b"nistp384", 521: b"nistp521"}[size]
    point = key.public_key().public_bytes(ser.Encoding.X962, ser.PublicFormat.UncompressedPoint)
    fields = sstr(name) + sstr(point)
    return b"ecdsa-sha2-" + name, fields, fields + mp(n.private_value), mp(n.private_value)
def plain_blob(key):
    kind, public, _, _ = numbers(key)
    return sstr(kind) + public
def agent_form(key):
    kind, _, private, _ = numbers(key)
    return sstr(kind) + private

# ---- signatures as SSH carries them (for the certificates' authorities)
def ssh_sign(key, data, rsa_hash="rsa-sha2-512"):
    if isinstance(key, ed25519.Ed25519PrivateKey): return sstr(b"ssh-ed25519") + sstr(key.sign(data))
    if isinstance(key, rsa.RSAPrivateKey):
        h = {"rsa-sha2-512": hashes.SHA512(), "rsa-sha2-256": hashes.SHA256(), "ssh-rsa": hashes.SHA1()}[rsa_hash]
        return sstr(rsa_hash.encode()) + sstr(key.sign(data, apad.PKCS1v15(), h))
    if isinstance(key, dsa.DSAPrivateKey):
        r, s_ = autils.decode_dss_signature(key.sign(data, hashes.SHA1()))
        return sstr(b"ssh-dss") + sstr(r.to_bytes(20, "big") + s_.to_bytes(20, "big"))
    size = key.curve.key_size
    h = {256: hashes.SHA256(), 384: hashes.SHA384(), 521: hashes.SHA512()}[size]
    r, s_ = autils.decode_dss_signature(key.sign(data, ec.ECDSA(h)))
    return sstr(numbers(key)[0]) + sstr(mp(r) + mp(s_))

def certificate(kind, public_fields, ca, serial=7, cert_type=1, key_id=b"alice's key", principals=(b"alice", b"root"), after=1700000000, before=0xFFFFFFFFFFFFFFFF,
                rsa_hash="rsa-sha2-512", options=b"", damage=None):
    """PROTOCOL.certkeys: the certificate blob for a key's public fields, signed by `ca`."""
    name = kind.replace(b"@openssh.com", b"") + b"-cert-v01@openssh.com"
    extensions = b"".join(sstr(n) + sstr(b"") for n in (b"permit-X11-forwarding", b"permit-agent-forwarding", b"permit-port-forwarding", b"permit-pty", b"permit-user-rc"))
    body = (sstr(name) + sstr(os.urandom(32)) + public_fields + struct.pack(">QI", serial, cert_type) + sstr(key_id) + sstr(b"".join(sstr(p) for p in principals)) +
            struct.pack(">QQ", after, before) + sstr(options) + sstr(extensions) + sstr(b"") + sstr(plain_blob(ca)))
    signature = ssh_sign(ca, body, rsa_hash)
    if damage == "signature": signature = signature[:-1] + bytes([signature[-1] ^ 1])
    return body + sstr(signature)
def cert_line(blob, comment=b"alice@example"):
    _, at = take(blob, 0)
    return blob[4:at] + b" " + base64.b64encode(blob) + b" " + comment + b"\n"

# ---- PuTTY's file (PuTTY manual, appendix C)
def ppk_private(key):
    if isinstance(key, ed25519.Ed25519PrivateKey):
        seed = key.private_bytes(ser.Encoding.Raw, ser.PrivateFormat.Raw, ser.NoEncryption())
        return sstr(seed.rstrip(b"\0"))        # the seed as a little endian number without its high zero bytes
    if isinstance(key, rsa.RSAPrivateKey):
        n = key.private_numbers(); return mp(n.d) + mp(n.p) + mp(n.q) + mp(n.iqmp)
    if isinstance(key, dsa.DSAPrivateKey): return mp(key.private_numbers().x)
    return mp(key.private_numbers().private_value)
def ppk(key, version=3, passphrase=None, comment=b"putty-key", flavour="Argon2id", memory=64, passes=2, lanes=1, newline=b"\n", public=None, kind=None, private=None):
    kind = kind or numbers(key)[0]; public = public or plain_blob(key); private = private if private is not None else ppk_private(key)
    encryption = b"aes256-cbc" if passphrase else b"none"
    lines64 = lambda b: [base64.b64encode(b)[i:i + 64] for i in range(0, len(base64.b64encode(b)), 64)]
    out = [b"PuTTY-User-Key-File-%d: %s" % (version, kind), b"Encryption: " + encryption, b"Comment: " + comment]
    out += [b"Public-Lines: %d" % len(lines64(public))] + lines64(public)
    stored = private
    if passphrase:
        private += hashlib.sha1(private).digest()[:-len(private) % 16]     # (PuTTY 0.74's padding; 0.75 pads with random bytes)
        if version == 3:
            salt = os.urandom(16)
            kdf = {"Argon2id": Argon2id, "Argon2i": Argon2i, "Argon2d": Argon2d}[flavour](salt=salt, length=80, iterations=passes, lanes=lanes, memory_cost=memory)
            material = kdf.derive(passphrase)
            cipher_key, iv, mac_key = material[:32], material[32:48], material[48:]
            out += [b"Key-Derivation: " + flavour.encode(), b"Argon2-Memory: %d" % memory, b"Argon2-Passes: %d" % passes, b"Argon2-Parallelism: %d" % lanes, b"Argon2-Salt: " + salt.hex().encode()]
        else:
            cipher_key = (hashlib.sha1(b"\0\0\0\0" + passphrase).digest() + hashlib.sha1(b"\0\0\0\1" + passphrase).digest())[:32]; iv = bytes(16)
            mac_key = hashlib.sha1(b"putty-private-key-file-mac-key" + passphrase).digest()
        e = Cipher(algorithms.AES(cipher_key), modes.CBC(iv)).encryptor(); stored = e.update(private) + e.finalize()
    else:
        mac_key = b"" if version == 3 else hashlib.sha1(b"putty-private-key-file-mac-key").digest()
    covered = private if version == 1 else sstr(kind) + sstr(encryption) + sstr(comment) + sstr(public) + sstr(private)
    mac = hmac.new(mac_key, covered, hashlib.sha256 if version == 3 else hashlib.sha1).hexdigest().encode()
    out += [b"Private-Lines: %d" % len(lines64(stored))] + lines64(stored) + [b"Private-MAC: " + mac]
    return newline.join(out) + newline

# ---- the openssl command, for the encrypted PEM and PKCS #8 forms
def openssl(args, data):
    with tempfile.NamedTemporaryFile() as f:
        f.write(data); f.flush()
        r = subprocess.run(["openssl"] + args[:1] + ["-in", f.name] + args[1:], capture_output=True)
    if r.returncode != 0: sys.exit("openssl %s: %s" % (" ".join(args), r.stderr.decode()))
    return r.stdout
LEGACY = ["-provider", "legacy", "-provider", "default"]

# ==== the vectors (tests/sftp_live.sh runs what is above this line for its PuTTY files; keep the marker)
ed = ed25519.Ed25519PrivateKey.generate()
r2048 = rsa.generate_private_key(65537, 2048)
r1024 = rsa.generate_private_key(65537, 1024)
r3072 = rsa.generate_private_key(3, 3072)
p256, p384, p521 = (ec.generate_private_key(c) for c in (ec.SECP256R1(), ec.SECP384R1(), ec.SECP521R1()))
k1 = ec.generate_private_key(ec.SECP256K1())
dsa1024 = dsa.generate_private_key(1024)
dsa2048 = dsa.generate_private_key(2048)      # a 256 bit q: SSH has no signature for it
ed_zero = ed25519.Ed25519PrivateKey.from_private_bytes(os.urandom(30) + b"\0\0")   # (PuTTY drops a seed's trailing zero bytes)
T, P8, SSL = ser.PrivateFormat.TraditionalOpenSSL, ser.PrivateFormat.PKCS8, ser.PrivateFormat.TraditionalOpenSSL

# name, file, passphrase, status, algorithm, bits, public blob
V = []
def add(name, data, passphrase, status, key=None, algorithm="", bits=0, blob=None):
    V.append((name, data, passphrase, status, algorithm, bits, (blob if blob is not None else plain_blob(key)) if status == "Ok" else b""))
def bits_of(key):
    if isinstance(key, ed25519.Ed25519PrivateKey): return 256
    if isinstance(key, ec.EllipticCurvePrivateKey): return key.curve.key_size
    return key.key_size
def good(name, data, key, passphrase=b""): add(name, data, passphrase, "Ok", key, numbers(key)[0].decode(), bits_of(key))
for key in (ed, r2048, p256): assert plain_blob(key) == pub_blob(key)

add("ed25519 openssh", openssh(ed), b"", "Ok", ed, "ssh-ed25519", 256)
add("ed25519 openssh aes256-ctr", openssh(ed, b"correct horse"), b"correct horse", "Ok", ed, "ssh-ed25519", 256)
add("ed25519 openssh aes256-ctr no passphrase", openssh(ed, b"correct horse"), b"", "LoginRequired")
add("ed25519 openssh aes256-ctr wrong passphrase", openssh(ed, b"correct horse"), b"battery staple", "LoginFailed")
for cipher in ("aes256-ctr", "aes192-ctr", "aes128-ctr", "aes256-cbc", "aes192-cbc", "aes128-cbc", "aes256-gcm@openssh.com", "aes128-gcm@openssh.com", "chacha20-poly1305@openssh.com", "3des-cbc"):
    add("ed25519 " + cipher, reencrypt(openssh(ed), cipher, b"tr0ub4dor&3"), b"tr0ub4dor&3", "Ok", ed, "ssh-ed25519", 256)
    add("ed25519 " + cipher + " wrong passphrase", reencrypt(openssh(ed), cipher, b"tr0ub4dor&3"), b"Tr0ub4dor&3", "LoginFailed")
add("rsa2048 chacha20", reencrypt(openssh(r2048), "chacha20-poly1305@openssh.com", b"pw"), b"pw", "Ok", r2048, "ssh-rsa", 2048)
add("p384 aes256-gcm", reencrypt(openssh(p384), "aes256-gcm@openssh.com", b"pw"), b"pw", "Ok", p384, "ecdsa-sha2-nistp384", 384)
add("rsa2048 3des-cbc", reencrypt(openssh(r2048), "3des-cbc", b"pw"), b"pw", "Ok", r2048, "ssh-rsa", 2048)
add("ed25519 blowfish-cbc", reencrypt(openssh(ed), "blowfish-cbc", b"pw"), b"pw", "Unsupported")
add("ed25519 100000 rounds asked", reencrypt(openssh(ed), "aes256-ctr", b"pw", rounds=100000, derive=False), b"", "LoginRequired")
add("ed25519 too many rounds", reencrypt(openssh(ed), "aes256-ctr", b"pw", rounds=(1 << 20) + 1, derive=False), b"pw", "Unsupported")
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

# DSA in every container (OpenSSH's own made here: the cryptography package no longer writes it)
dsa_file = raw_openssh(plain_blob(dsa1024), agent_form(dsa1024))
good("dsa openssh", dsa_file, dsa1024)
good("dsa openssh aes256-ctr", reencrypt(dsa_file, "aes256-ctr", b"pw"), dsa1024, b"pw")
good("dsa pem", pem(dsa1024, T), dsa1024)
good("dsa pkcs8", pem(dsa1024, P8), dsa1024)
add("dsa 2048/256 pem (no SSH signature)", pem(dsa2048, T), b"", "Unsupported")
add("dsa 2048/256 pkcs8 (no SSH signature)", pem(dsa2048, P8), b"", "Unsupported")

# The old PEM encryption: written by openssl (and one by the cryptography package)
good("rsa legacy pem (cryptography: aes-256-cbc)", pem(r2048, T, b"pw"), r2048, b"pw")
add("rsa legacy pem no passphrase", pem(r2048, T, b"pw"), b"", "LoginRequired")
add("rsa legacy pem wrong passphrase", pem(r2048, T, b"pw"), b"wp", "LoginFailed")
for flag in ("-aes128", "-aes192", "-aes256", "-des3", "-des"):
    extra = LEGACY if flag == "-des" else []
    good("rsa legacy pem " + flag, openssl(["rsa", "-traditional", flag, "-passout", "pass:legacy pw"] + extra, pem(r2048, T)), r2048, b"legacy pw")
good("p256 legacy pem -aes128", openssl(["ec", "-aes128", "-passout", "pass:legacy pw"], pem(p256, T)), p256, b"legacy pw")
good("p521 legacy pem -des3", openssl(["ec", "-des3", "-passout", "pass:legacy pw"], pem(p521, T)), p521, b"legacy pw")
good("dsa legacy pem -aes256", openssl(["dsa", "-aes256", "-passout", "pass:legacy pw"], pem(dsa1024, T)), dsa1024, b"legacy pw")
add("dsa legacy pem -aes256 wrong passphrase", openssl(["dsa", "-aes256", "-passout", "pass:legacy pw"], pem(dsa1024, T)), b"Legacy pw", "LoginFailed")
add("rsa legacy pem camellia (not read)", openssl(["rsa", "-traditional", "-camellia128", "-passout", "pass:legacy pw"], pem(r2048, T)), b"legacy pw", "Unsupported")

# PKCS #8 EncryptedPrivateKeyInfo: written by openssl (and one by the cryptography package)
good("rsa pkcs8 encrypted (cryptography)", pem(r2048, P8, b"pw"), r2048, b"pw")
add("rsa pkcs8 encrypted no passphrase", pem(r2048, P8, b"pw"), b"", "LoginRequired")
add("rsa pkcs8 encrypted wrong passphrase", pem(r2048, P8, b"pw"), b"wp", "LoginFailed")
def topk8(key, args): return openssl(["pkcs8", "-topk8", "-passout", "pass:p8 päss"] + args, pem(key, P8))
P8PW = "p8 päss".encode()
for cipher, prf, key in (("aes-128-cbc", "hmacWithSHA1", ed), ("aes-192-cbc", "hmacWithSHA256", p256), ("aes-256-cbc", "hmacWithSHA384", r2048), ("aes-256-cbc", "hmacWithSHA512", dsa1024),
                         ("des3", "hmacWithSHA224", p384), ("des", "hmacWithSHA256", ed)):
    good("pkcs8 pbes2 %s %s" % (cipher, prf), topk8(key, ["-v2", cipher, "-v2prf", prf, "-iter", "1500"] + (LEGACY if cipher == "des" else [])), key, P8PW)
good("pkcs8 pbes2 default prf", topk8(p521, ["-v2", "aes-128-cbc", "-v2prf", "hmacWithSHA1"]), p521, P8PW)
good("pkcs8 scrypt aes-256-cbc", topk8(ed, ["-scrypt", "-scrypt_N", "1024", "-scrypt_r", "8", "-scrypt_p", "2"]), ed, P8PW)
good("pkcs8 scrypt aes-128-cbc", topk8(r2048, ["-scrypt", "-scrypt_N", "256", "-scrypt_r", "4", "-scrypt_p", "1", "-v2", "aes-128-cbc"]), r2048, P8PW)
add("pkcs8 scrypt wrong passphrase", topk8(ed, ["-scrypt", "-scrypt_N", "1024"]), b"p8 pass", "LoginFailed")
good("pkcs8 PBE-SHA1-3DES", topk8(r2048, ["-v1", "PBE-SHA1-3DES", "-iter", "1500"]), r2048, P8PW)
good("pkcs8 PBE-SHA1-2DES", topk8(p256, ["-v1", "PBE-SHA1-2DES", "-iter", "1500"]), p256, P8PW)
good("pkcs8 PBE-MD5-DES", topk8(ed, ["-v1", "PBE-MD5-DES", "-iter", "1500"] + LEGACY), ed, P8PW)
good("pkcs8 PBE-SHA1-DES", topk8(dsa1024, ["-v1", "PBE-SHA1-DES", "-iter", "1500"] + LEGACY), dsa1024, P8PW)
add("pkcs8 PBE-SHA1-3DES wrong passphrase", topk8(r2048, ["-v1", "PBE-SHA1-3DES"]), b"p8 pass", "LoginFailed")
add("pkcs8 PBE-SHA1-RC2-40 (not read)", topk8(ed, ["-v1", "PBE-SHA1-RC2-40"] + LEGACY), P8PW, "Unsupported")
add("pkcs8 pbes2 aes-256-cfb (not read)", topk8(ed, ["-v2", "aes-256-cfb"]), P8PW, "Unsupported")

# PuTTY's files
for name, key in (("ed25519", ed), ("rsa2048", r2048), ("p256", p256), ("p384", p384), ("p521", p521), ("dsa", dsa1024)):
    good("ppk3 " + name, ppk(key, 3), key)
    good("ppk3 " + name + " encrypted", ppk(key, 3, b"putty pw"), key, b"putty pw")
    good("ppk2 " + name, ppk(key, 2), key)
    good("ppk2 " + name + " encrypted", ppk(key, 2, b"putty pw"), key, b"putty pw")
good("ppk3 ed25519 argon2i", ppk(ed, 3, b"putty pw", flavour="Argon2i", memory=128, passes=3, lanes=2), ed, b"putty pw")
good("ppk3 ed25519 argon2d", ppk(ed, 3, b"putty pw", flavour="Argon2d", memory=96, passes=1, lanes=3), ed, b"putty pw")
good("ppk3 ed25519 argon2id as puttygen sets it", ppk(ed, 3, b"putty pw", memory=8192, passes=8, lanes=1), ed, b"putty pw")
good("ppk3 ed25519, CRLF line ends", ppk(ed, 3, b"putty pw", newline=b"\r\n"), ed, b"putty pw")
good("ppk3 ed25519, seed ending in zero bytes", ppk(ed_zero, 3), ed_zero)
good("ppk2 ed25519, seed ending in zero bytes, encrypted", ppk(ed_zero, 2, b"putty pw"), ed_zero, b"putty pw")
# The seed's number as an mpint (big endian, a zero in front of a set high bit), as writers other than today's PuTTY put it.
ed_high = ed25519.Ed25519PrivateKey.from_private_bytes(os.urandom(31) + b"\xC3")
def seed_mpint(key): return mp(int.from_bytes(key.private_bytes(ser.Encoding.Raw, ser.PrivateFormat.Raw, ser.NoEncryption()), "little"))
good("ppk2 ed25519, the seed as an mpint", ppk(ed_high, 2, private=seed_mpint(ed_high)), ed_high)
good("ppk3 ed25519, the seed as an mpint, encrypted", ppk(ed_high, 3, b"putty pw", private=seed_mpint(ed_high)), ed_high, b"putty pw")
good("ppk3 ed25519, a short seed as an mpint", ppk(ed_zero, 3, private=seed_mpint(ed_zero)), ed_zero)
good("ppk1 rsa2048", ppk(r2048, 1), r2048)
add("ppk3 ed25519 no passphrase", ppk(ed, 3, b"putty pw"), b"", "LoginRequired")
add("ppk3 ed25519 wrong passphrase", ppk(ed, 3, b"putty pw"), b"Putty pw", "LoginFailed")
add("ppk2 rsa2048 no passphrase", ppk(r2048, 2, b"putty pw"), b"", "LoginRequired")
add("ppk2 rsa2048 wrong passphrase", ppk(r2048, 2, b"putty pw"), b"Putty pw", "LoginFailed")
add("ppk3 ed25519 with another key's private part", ppk(ed, 3, private=ppk_private(ed_zero)), b"", "Corrupt")
add("ppk3 ed448 (not read)", ppk(None, 3, kind=b"ssh-ed448", public=sstr(b"ssh-ed448") + sstr(os.urandom(57)), private=sstr(os.urandom(57))), b"", "Unsupported")
add("ppk4 (a version not known)", ppk(ed, 3).replace(b"File-3", b"File-4"), b"", "Unsupported")
add("ppk3 ed25519 argon2 memory beyond the limit", ppk(ed, 3, b"putty pw").replace(b"Argon2-Memory: 64", b"Argon2-Memory: 2000000"), b"putty pw", "Unsupported")

# Security keys: the key handle is all a file has. (Here it is "TCOS" and the private key, which the software authenticator of the tests
# signs with; a real authenticator's handle is the key wrapped with a secret that never leaves it.)
sk_ed, sk_ec = ed25519.Ed25519PrivateKey.generate(), ec.generate_private_key(ec.SECP256R1())
def sk_parts(key, application=b"ssh:", flags=1):
    if isinstance(key, ed25519.Ed25519PrivateKey):
        kind = b"sk-ssh-ed25519@openssh.com"
        public = sstr(key.public_key().public_bytes(ser.Encoding.Raw, ser.PublicFormat.Raw))
        handle = b"TCOS" + key.private_bytes(ser.Encoding.Raw, ser.PrivateFormat.Raw, ser.NoEncryption())
    else:
        kind = b"sk-ecdsa-sha2-nistp256@openssh.com"
        public = sstr(b"nistp256") + sstr(key.public_key().public_bytes(ser.Encoding.X962, ser.PublicFormat.UncompressedPoint))
        handle = b"TCOS" + key.private_numbers().private_value.to_bytes(32, "big")
    public += sstr(application)
    tail = struct.pack("B", flags) + sstr(handle) + sstr(b"")
    return kind, public, tail, handle
SK = []
for name, key in (("sk-ed25519", sk_ed), ("sk-ecdsa", sk_ec)):
    kind, public, tail, handle = sk_parts(key)
    blob = sstr(kind) + public
    file = raw_openssh(blob, blob + tail)
    add(name + " openssh", file, b"", "Ok", None, kind.decode(), 256, blob)
    add(name + " openssh chacha20", reencrypt(file, "chacha20-poly1305@openssh.com", b"pw"), b"pw", "Ok", None, kind.decode(), 256, blob)
    SK.append((name + " openssh", handle, 1))
kind, public, tail, handle = sk_parts(sk_ed, flags=0x05)
add("sk-ed25519 verify-required openssh", raw_openssh(sstr(kind) + public, sstr(kind) + public + tail), b"", "Ok", None, kind.decode(), 256, sstr(kind) + public)
SK.append(("sk-ed25519 verify-required openssh", handle, 5))

add("ed25519 openssh, CRLF line ends", openssh(ed).replace(b"\n", b"\r\n"), b"", "Ok", ed, "ssh-ed25519", 256)
add("ed25519 openssh, text around it", b"# my key\n\n" + openssh(ed) + b"\ntrailing words\n", b"", "Ok", ed, "ssh-ed25519", 256)
add("a public key line", ed.public_key().public_bytes(ser.Encoding.OpenSSH, ser.PublicFormat.OpenSSH), b"", "Corrupt")
add("a certificate block", b"-----BEGIN CERTIFICATE-----\nAAAA\n-----END CERTIFICATE-----\n", b"", "Corrupt")
add("putty, cut short", b"PuTTY-User-Key-File-3: ssh-ed25519\nEncryption: none\n", b"", "Corrupt")
add("ssh.com's format (not read)", b"---- BEGIN SSH2 ENCRYPTED PRIVATE KEY ----\nAAAA\n---- END SSH2 ENCRYPTED PRIVATE KEY ----\n", b"", "Corrupt")
add("empty", b"", b"", "Corrupt")

# ---- the agent protocol's form of every key (what SSH_AGENTC_ADD_IDENTITY carries behind its message number)
A = [("ed25519 openssh", agent_form(ed)), ("rsa2048 openssh", agent_form(r2048)), ("rsa3072 e=3 openssh", agent_form(r3072)), ("p256 openssh", agent_form(p256)),
     ("p384 openssh", agent_form(p384)), ("p521 openssh", agent_form(p521)), ("dsa openssh", agent_form(dsa1024))]
for name, key in (("sk-ed25519 openssh", sk_ed), ("sk-ecdsa openssh", sk_ec)):
    kind, public, tail, _ = sk_parts(key)
    A.append((name, sstr(kind) + public + tail))

# ---- certificates: name, the key file's name, the contents of <key>-cert.pub, status; then what it says
ca_ed, ca_rsa, ca_ec, ca_dsa = ed25519.Ed25519PrivateKey.generate(), rsa.generate_private_key(65537, 2048), ec.generate_private_key(ec.SECP384R1()), dsa.generate_private_key(1024)
C = []
def cert(name, key_name, blob, status="Ok", ca=None, line=None, **says):
    C.append((name, key_name, line if line is not None else cert_line(blob), status, says.get("serial", 7), says.get("key_id", b"alice's key"),
              b",".join(says.get("principals", (b"alice", b"root"))), says.get("after", 1700000000), says.get("before", 0xFFFFFFFFFFFFFFFF), plain_blob(ca) if ca else b"", blob if status == "Ok" else b""))
def cert_of(key, ca, **kw):
    kind, public, _, _ = numbers(key)
    return certificate(kind, public, ca, **kw)
for name, key in (("ed25519 openssh", ed), ("rsa2048 openssh", r2048), ("p256 openssh", p256), ("p384 openssh", p384), ("p521 openssh", p521), ("dsa openssh", dsa1024)):
    cert(name.split()[0] + " by ed25519 CA", name, cert_of(key, ca_ed), ca=ca_ed)
cert("ed25519 by rsa CA (rsa-sha2-512)", "ed25519 openssh", cert_of(ed, ca_rsa), ca=ca_rsa)
cert("ed25519 by rsa CA (rsa-sha2-256)", "ed25519 openssh", cert_of(ed, ca_rsa, rsa_hash="rsa-sha2-256"), ca=ca_rsa)
cert("rsa by ecdsa CA", "rsa2048 openssh", cert_of(r2048, ca_ec, serial=1 << 40, key_id=b"", principals=(), after=0, before=1800000000), ca=ca_ec,
     serial=1 << 40, key_id=b"", principals=(), after=0, before=1800000000)
cert("p256 by dsa CA", "p256 openssh", cert_of(p256, ca_dsa, principals=(b"bob",)), ca=ca_dsa, principals=(b"bob",))
for name, key in (("sk-ed25519 openssh", sk_ed), ("sk-ecdsa openssh", sk_ec)):
    kind, public, _, _ = sk_parts(key)
    cert(name.split()[0] + " by ed25519 CA", name, certificate(kind, public, ca_ed), ca=ca_ed)
# One written by the cryptography package itself.
from cryptography.hazmat.primitives.serialization import SSHCertificateBuilder, SSHCertificateType
built = (SSHCertificateBuilder().public_key(ed.public_key()).serial(99).type(SSHCertificateType.USER).key_id(b"built").valid_principals([b"alice"]).valid_after(1700000000)
         .valid_before(1900000000).add_extension(b"permit-pty", b"").sign(ca_ec))
built_line = built.public_bytes() + b"\n"
cert("ed25519 by the cryptography package", "ed25519 openssh", base64.b64decode(built_line.split()[1]), ca=ca_ec, line=built_line, serial=99, key_id=b"built", principals=(b"alice",),
     after=1700000000, before=1900000000)
good_cert = cert_of(ed, ca_ed)
cert("the blob itself, not the line", "ed25519 openssh", good_cert, ca=ca_ed, line=good_cert)
cert("a comment line and CRLF around it", "ed25519 openssh", good_cert, ca=ca_ed, line=b"# from the authority\r\n" + cert_line(good_cert).replace(b"\n", b"\r\n"))
cert("another key's certificate", "p256 openssh", good_cert, "InvalidArgument")
cert("a host certificate", "ed25519 openssh", cert_of(ed, ca_ed, cert_type=2), "AccessDenied")
cert("the authority's signature is wrong", "ed25519 openssh", cert_of(ed, ca_ed, damage="signature"), "Corrupt")
cert("a type that does not exist", "ed25519 openssh", cert_of(ed, ca_ed, cert_type=3), "Corrupt")
cert("the type in front is another", "ed25519 openssh", good_cert, "Corrupt", line=b"ssh-rsa-cert-v01@openssh.com " + base64.b64encode(good_cert) + b"\n")
cert("a public key, no certificate", "ed25519 openssh", plain_blob(ed), "Corrupt", line=b"ssh-ed25519 " + base64.b64encode(plain_blob(ed)) + b" me\n")
cert("an ed448 certificate (not read)", "ed25519 openssh", sstr(b"ssh-ed448-cert-v01@openssh.com") + good_cert[4 + 32:], "Unsupported",
     line=b"ssh-ed448-cert-v01@openssh.com " + base64.b64encode(sstr(b"ssh-ed448-cert-v01@openssh.com") + good_cert[4 + 32:]) + b"\n")
# The agent form of keys with certificates.
for name, key in (("ed25519 openssh", ed), ("rsa2048 openssh", r2048), ("p384 openssh", p384), ("dsa openssh", dsa1024)):
    blob = cert_of(key, ca_ed)
    kind, _, _, tail = numbers(key)
    A.append((name + " +cert", sstr(kind + b"-cert-v01@openssh.com") + sstr(blob) + tail))
for name, key in (("sk-ed25519 openssh", sk_ed), ("sk-ecdsa openssh", sk_ec)):
    kind, public, tail, _ = sk_parts(key)
    blob = certificate(kind, public, ca_ed)
    own = public if key is sk_ed else public[len(sstr(b"nistp256")) + 4 + 65:]     # (the Ed25519 form repeats the public key, the ECDSA one does not)
    A.append((name + " +cert", sstr(kind.replace(b"@openssh.com", b"") + b"-cert-v01@openssh.com") + sstr(blob) + own + tail))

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
print("// Keys in the form the agent protocol carries them (SSH_AGENTC_ADD_IDENTITY, without the comment): `key` names the key file above that")
print("// holds the same key; a name ending in \" +cert\" is the certificate form.")
print("struct SshAgentVector { const char* key; const char* bytes; uint32_t size; };")
print("static const SshAgentVector kSshAgentVectors[] = {")
for name, data in A: print('    {"%s",\n     %s, %d},' % (name, cstr(data), len(data)))
print("};")
print("// Certificates (the contents of <key>-cert.pub) for the key file `key`, what SshPrivateKey::set_certificate must make of them, and what they say.")
print("struct SshCertVector { const char* name; const char* key; const char* file; uint32_t file_size; filesystem::Status status; uint64_t serial; const char* key_id; const char* principals;")
print("                       uint64_t valid_after, valid_before; const char* authority; uint32_t authority_size; const char* blob; uint32_t blob_size; };")
print("static const SshCertVector kSshCertVectors[] = {")
for name, key_name, line, status, serial, key_id, principals, after, before, authority, blob in C:
    print('    {"%s", "%s",\n     %s, %d,\n     filesystem::Status::%s, %dull, %s, %s, %dull, %dull,\n     %s, %d,\n     %s, %d},' %
          (name, key_name, cstr(line), len(line), status, serial, cstr(key_id), cstr(principals), after, before, cstr(authority), len(authority), cstr(blob), len(blob)))
print("};")
print("// The security keys above: the key handle (\"TCOS\" and the private key, for the tests' software authenticator) and the key's flags.")
print("struct SshSkVector { const char* key; const char* handle; uint32_t handle_size; uint8_t flags; };")
print("static const SshSkVector kSshSkVectors[] = {")
for name, handle, flags in SK: print('    {"%s", %s, %d, %d},' % (name, cstr(handle), len(handle), flags))
print("};")
