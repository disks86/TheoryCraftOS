#!/usr/bin/env python3
# A small SFTP server for testing, built on paramiko: password login (alice / secret) and a folder served as the root. The host key is made on
# the first run in the given directory (with ssh-keygen, or without it where there is none): --key rsa, ecdsa or ed25519. Usage: sftp_test_server.py PORT ROOT KEYDIR [--key TYPE] [--cipher NAME] [--mac NAME]
# (--cipher / --mac limit what the server offers, e.g. aes256-ctr, hmac-sha2-512)
# Logins: --authorized FILE (may be given several times): a public key ("ssh-ed25519 AAAA...") alice may log in with. --cert-authority FILE
# (several too): the public key of an authority whose user certificates are taken, for the principals they name. --interactive:
# keyboard-interactive in two rounds ("Password: " hidden, wants "secret"; then "Code: " shown, wants "424242"). --auths LIST: what the server
# says it takes (default: password, plus publickey / keyboard-interactive when those options are there). --then-password: a key is not
# enough, the password is wanted after it (partial success). --banner TEXT: shown before the login. --home DIR: the folder (below the root)
# a relative path starts in, i.e. what REALPATH "." gives.
# Prints "fingerprint HEX" (SHA-256 of the host key blob) once it listens.
import base64, hashlib, os, shutil, socket, stat, subprocess, sys, threading
import time
import paramiko
if os.environ.get("SFTP_LOG"): paramiko.util.log_to_file(os.environ["SFTP_LOG"], "DEBUG")

port, root, keydir = int(sys.argv[1]), os.path.abspath(sys.argv[2]), sys.argv[3]
keytype = sys.argv[sys.argv.index("--key") + 1] if "--key" in sys.argv else "ed25519"
os.makedirs(keydir, exist_ok=True)
path = os.path.join(keydir, "host_" + keytype)
if not os.path.exists(path):
    if shutil.which("ssh-keygen"):
        subprocess.run(["ssh-keygen", "-q", "-t", keytype, "-N", ""] + (["-m", "PEM"] if keytype != "ed25519" else []) + ["-f", path], check=True)
    elif keytype == "rsa": paramiko.RSAKey.generate(2048).write_private_key_file(path)
    elif keytype == "ecdsa": paramiko.ECDSAKey.generate().write_private_key_file(path)
    else:   # (a machine without OpenSSH: paramiko cannot make this kind itself)
        from cryptography.hazmat.primitives import serialization
        from cryptography.hazmat.primitives.asymmetric import ed25519
        with open(path, "wb") as f:
            f.write(ed25519.Ed25519PrivateKey.generate().private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.OpenSSH, serialization.NoEncryption()))
host_key = {"rsa": paramiko.RSAKey, "ecdsa": paramiko.ECDSAKey, "ed25519": paramiko.Ed25519Key}[keytype](filename=path)

def option(name, default=None): return sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default
home = "/" + option("--home", "").strip("/")
authorities = [base64.b64decode(open(sys.argv[i + 1]).read().split()[1]) for i, a in enumerate(sys.argv) if a == "--cert-authority"]
def certificate_refused(user, key_type, blob):
    """Why the server does not take this OpenSSH certificate for `user` (None: it does): what sshd checks for TrustedUserCAKeys. The
    certificate is read and its signature verified by the cryptography package."""
    from cryptography.hazmat.primitives import serialization
    try:
        cert = serialization.load_ssh_public_identity(key_type.encode() + b" " + base64.b64encode(blob))
        cert.verify_cert_signature()
    except Exception as e:
        return "not a certificate with a good signature (%s)" % type(e).__name__
    signer = cert.signature_key().public_bytes(serialization.Encoding.OpenSSH, serialization.PublicFormat.OpenSSH)
    if base64.b64decode(signer.split()[1]) not in authorities: return "its authority is not trusted"
    if cert.type != serialization.SSHCertificateType.USER: return "not a user certificate"
    if not cert.valid_after <= time.time() < cert.valid_before: return "not valid now"
    if user.encode() not in cert.valid_principals: return "not for this user"
    if cert.critical_options: return "critical options this server does not know"
    return None
authorized = [base64.b64decode(open(sys.argv[i + 1]).read().split()[1]) for i, a in enumerate(sys.argv) if a == "--authorized"]
interactive = "--interactive" in sys.argv
auths = option("--auths", ",".join((["publickey"] if authorized or authorities else []) + (["keyboard-interactive"] if interactive else []) + ["password"]))

def real(p):
    if not p.startswith("/"): p = os.path.join(home, p)   # (a relative path starts in the home folder)
    full = os.path.normpath(os.path.join(root, p.lstrip("/")))
    if full != root and not full.startswith(root + os.sep): raise OSError(13, "outside")
    return full

def attrs(path, name=None):
    a = paramiko.SFTPAttributes.from_stat(os.stat(path))
    if name: a.filename = name
    return a

class Handle(paramiko.SFTPHandle):
    def stat(self):
        try: return paramiko.SFTPAttributes.from_stat(os.fstat(self.readfile.fileno() if self.readfile else self.writefile.fileno()))
        except OSError as e: return paramiko.SFTPServer.convert_errno(e.errno)
    def chattr(self, attr):
        try:
            if attr.st_size is not None: os.ftruncate((self.writefile or self.readfile).fileno(), attr.st_size)
        except OSError as e: return paramiko.SFTPServer.convert_errno(e.errno)
        return paramiko.SFTP_OK

class Files(paramiko.SFTPServerInterface):
    def list_folder(self, p):
        try:
            full = real(p)
            return [attrs(os.path.join(full, n), n) for n in sorted(os.listdir(full))]
        except OSError as e: return paramiko.SFTPServer.convert_errno(e.errno)
    def stat(self, p):
        try: return attrs(real(p))
        except OSError as e: return paramiko.SFTPServer.convert_errno(e.errno)
    def lstat(self, p):
        try: return paramiko.SFTPAttributes.from_stat(os.lstat(real(p)))
        except OSError as e: return paramiko.SFTPServer.convert_errno(e.errno)
    def open(self, p, flags, attr):
        try:
            full = real(p)
            fd = os.open(full, flags, 0o644)
        except OSError as e: return paramiko.SFTPServer.convert_errno(e.errno)
        if flags & os.O_WRONLY: mode = "ab" if flags & os.O_APPEND else "wb"
        elif flags & os.O_RDWR: mode = "a+b" if flags & os.O_APPEND else "r+b"
        else: mode = "rb"
        f = os.fdopen(fd, mode)
        h = Handle(flags); h.filename = full; h.readfile = f; h.writefile = f
        return h
    def remove(self, p):
        try: os.remove(real(p))
        except OSError as e: return paramiko.SFTPServer.convert_errno(e.errno)
        return paramiko.SFTP_OK
    def rename(self, a, b):
        try: os.rename(real(a), real(b))
        except OSError as e: return paramiko.SFTPServer.convert_errno(e.errno)
        return paramiko.SFTP_OK
    def mkdir(self, p, attr):
        try: os.mkdir(real(p))
        except OSError as e: return paramiko.SFTPServer.convert_errno(e.errno)
        return paramiko.SFTP_OK
    def rmdir(self, p):
        try: os.rmdir(real(p))
        except OSError as e: return paramiko.SFTPServer.convert_errno(e.errno)
        return paramiko.SFTP_OK
    def chattr(self, p, attr):
        try:
            full = real(p)
            if attr.st_size is not None: os.truncate(full, attr.st_size)
            if attr.st_mode is not None: os.chmod(full, attr.st_mode & 0o7777)
            if attr.st_mtime is not None: os.utime(full, (attr.st_mtime if attr.st_atime is None else attr.st_atime, attr.st_mtime))
        except OSError as e: return paramiko.SFTPServer.convert_errno(e.errno)
        return paramiko.SFTP_OK
    def canonicalize(self, p):
        relative = os.path.relpath(real(p), root)
        return "/" if relative == "." else "/" + relative

class Auth(paramiko.ServerInterface):
    def __init__(self):
        self.key_done = False     # (--then-password: the key was taken, the password is still wanted)
        self.round = 0
    def check_auth_password(self, user, password):
        if "--then-password" in sys.argv and not self.key_done: return paramiko.AUTH_FAILED
        return paramiko.AUTH_SUCCESSFUL if (user, password) == ("alice", "secret") else paramiko.AUTH_FAILED
    def check_auth_publickey(self, user, key):
        # (paramiko has checked the signature against this key when the request carried one; a request without one only asks)
        certificate = getattr(key, "public_blob", None)
        if certificate is not None and certificate.key_type.endswith("-cert-v01@openssh.com"):
            # paramiko takes the key out of a certificate and looks no further: the certificate itself is checked here.
            why = certificate_refused(user, certificate.key_type, certificate.key_blob)
            if why:
                print("certificate refused:", why, flush=True)
                return paramiko.AUTH_FAILED
            print("certificate", certificate.key_type, flush=True)
            return paramiko.AUTH_SUCCESSFUL
        if user != "alice" or key.asbytes() not in authorized: return paramiko.AUTH_FAILED
        print("publickey", key.get_name(), flush=True)
        if "--then-password" in sys.argv:
            self.key_done = True
            return paramiko.AUTH_PARTIALLY_SUCCESSFUL
        return paramiko.AUTH_SUCCESSFUL
    def check_auth_interactive(self, user, submethods):
        if not interactive or user != "alice": return paramiko.AUTH_FAILED
        self.round = 1
        q = paramiko.InteractiveQuery("Login", "Answer to get in")
        q.add_prompt("Password: ", False)
        return q
    def check_auth_interactive_response(self, responses):
        if self.round == 1:
            if list(responses) != ["secret"]: return paramiko.AUTH_FAILED
            self.round = 2
            q = paramiko.InteractiveQuery("Second step", "")
            q.add_prompt("Code: ", True)
            return q
        self.round = 0
        print("interactive", flush=True)
        return paramiko.AUTH_SUCCESSFUL if list(responses) == ["424242"] else paramiko.AUTH_FAILED
    def get_allowed_auths(self, user):
        if "--then-password" in sys.argv: return "password" if self.key_done else "publickey"
        return auths
    def get_banner(self):
        return (option("--banner") + "\n", "en-US") if "--banner" in sys.argv else (None, None)
    def check_channel_request(self, kind, chanid):
        return paramiko.OPEN_SUCCEEDED if kind == "session" else paramiko.OPEN_FAILED_ADMINISTRATIVELY_PROHIBITED

def serve(client):
    t = paramiko.Transport(client)
    t.add_server_key(host_key)
    if "--cipher" in sys.argv: t.get_security_options().ciphers = (sys.argv[sys.argv.index("--cipher") + 1],)
    if "--mac" in sys.argv: t.get_security_options().digests = (sys.argv[sys.argv.index("--mac") + 1],)
    t.set_subsystem_handler("sftp", paramiko.SFTPServer, Files)
    try: t.start_server(server=Auth())
    except Exception as e:
        sys.stderr.write("handshake: %r\n" % (e,)); return
    t.join()

sock = socket.socket(); sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
sock.bind(("127.0.0.1", port)); sock.listen(8)
blob = host_key.asbytes()
print("fingerprint", hashlib.sha256(blob).hexdigest(), flush=True)
while True:
    c, _ = sock.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
