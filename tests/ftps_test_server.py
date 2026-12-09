#!/usr/bin/env python3
# A small FTPS server for testing, built on pyftpdlib (with pyOpenSSL): explicit FTPS (AUTH TLS), or with --implicit TLS from the first byte; both
# need TLS on the control and data connections. With --plain it is an ordinary FTP server that knows no TLS at all. Users: alice / secret (read
# and write) and, unless --no-anonymous, "anonymous" (read only). The certificate is made on the first run in the given directory (self-signed,
# EC or RSA with --rsa). Prints "fingerprint HEX" (SHA-256 of the certificate in DER form) once it listens.
# --ipv6 listens on ::1 instead of 127.0.0.1; --mff adds an MFF command (facts modify and UNIX.mode) and takes SITE CHMOD away, --no-chmod takes
# SITE CHMOD away and has no MFF; --no-passive refuses EPSV and PASV, --no-active refuses PORT and EPRT.
# Usage: ftps_test_server.py PORT ROOT CERTDIR [--implicit] [--plain] [--no-anonymous] [--rsa] [--no-mlsd] [--ipv6] [--mff] [--no-chmod]
#                            [--no-passive] [--no-active]
import hashlib, os, ssl, subprocess, sys
from pyftpdlib.authorizers import DummyAuthorizer
from pyftpdlib.handlers import TLS_FTPHandler, FTPHandler
from pyftpdlib.servers import ThreadedFTPServer

port, root, certdir = int(sys.argv[1]), os.path.abspath(sys.argv[2]), sys.argv[3]
implicit, anonymous, rsa, mlsd = "--implicit" in sys.argv, "--no-anonymous" not in sys.argv, "--rsa" in sys.argv, "--no-mlsd" not in sys.argv
plain = "--plain" in sys.argv
ipv6, mff, chmod = "--ipv6" in sys.argv, "--mff" in sys.argv, "--no-chmod" not in sys.argv and "--mff" not in sys.argv
passive, active = "--no-passive" not in sys.argv, "--no-active" not in sys.argv
Base = FTPHandler if plain else TLS_FTPHandler
os.makedirs(certdir, exist_ok=True)
cert, key = os.path.join(certdir, "cert-%s.pem" % ("rsa" if rsa else "ec")), os.path.join(certdir, "key-%s.pem" % ("rsa" if rsa else "ec"))
if not os.path.exists(cert):
    algo = ["-newkey", "rsa:2048"] if rsa else ["-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1"]
    subprocess.run(["openssl", "req", "-x509", "-nodes", "-days", "30", "-subj", "/CN=localhost", "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1,IP:::1",
                    "-keyout", key, "-out", cert] + algo, check=True, capture_output=True)
der = ssl.PEM_cert_to_DER_cert(open(cert).read())

authorizer = DummyAuthorizer()
authorizer.add_user("alice", "secret", root, perm="elradfmwMT")
if anonymous: authorizer.add_anonymous(root, perm="elr")

class Handler(Base):
    certfile, keyfile = cert, key
    tls_control_required = True
    tls_data_required = True
    banner_sent = False
    def handle(self):
        if implicit:
            self.secure_connection(self.ssl_context)   # (the banner goes out once the handshake is done)
        else:
            super().handle()
    def handle_ssl_established(self):
        super().handle_ssl_established()
        if implicit and not self.banner_sent:
            self.banner_sent = True
            super().handle()
    proto_cmds = dict(Base.proto_cmds)
    if not chmod:
        proto_cmds = {k: v for k, v in proto_cmds.items() if k != "SITE CHMOD"}
    if not passive:
        def ftp_EPSV(self, line): self.respond("500 not understood")
        def ftp_PASV(self, line): self.respond("500 not understood")
    if not active:
        def ftp_PORT(self, line): self.respond("500 not understood")
        def ftp_EPRT(self, line): self.respond("500 not understood")
    if mff:
        proto_cmds["MFF"] = dict(perm=None, auth=True, arg=True, help="Syntax: MFF <SP> fact=value; <SP> path (change facts of a file).")
        def ftp_MFF(self, line):
            facts, sep, path = line.partition("; ")
            if not sep or not path:
                return self.respond("501 syntax error")
            if self.username == "anonymous":
                return self.respond("550 not enough privileges")
            real = self.fs.ftp2fs(path)
            if not self.fs.validpath(real) or not os.path.lexists(real):
                return self.respond("550 no such file")
            try:
                for fact in facts.split(";"):
                    name, _, value = fact.partition("=")
                    if name.lower() == "unix.mode": os.chmod(real, int(value, 8))
                    elif name.lower() == "modify":
                        import calendar, time
                        t = calendar.timegm(time.strptime(value[:14], "%Y%m%d%H%M%S"))
                        os.utime(real, (t, t))
                    else: return self.respond("504 fact not supported")
            except (OSError, ValueError) as e:
                return self.respond("550 %s" % e)
            self.respond("213 %s; %s" % (facts, path))
        def ftp_FEAT(self, line):
            sent, push = [], self.push
            self.push = sent.append
            try:
                super().ftp_FEAT(line)
            finally:
                del self.push
            text = "".join(sent)
            end = text.rindex("211 ")
            push(text[:end] + " MFF modify;UNIX.mode;\r\n" + text[end:])
    if not mlsd:
        proto_cmds = {k: v for k, v in proto_cmds.items() if k not in ("MLSD", "MLST")}
        def ftp_FEAT(self, line):
            self.push("211-Features:\r\n UTF8\r\n REST STREAM\r\n SIZE\r\n211 End\r\n")
        def ftp_MLSD(self, path): self.respond("500 not understood")
        def ftp_MLST(self, path): self.respond("500 not understood")

import logging
from pyftpdlib.log import config_logging
config_logging(level=logging.DEBUG)   # (every command and reply, for the tests that look at what was sent)
Handler.authorizer = authorizer
Handler.passive_ports = range(port + 1000, port + 1100) if port < 60000 else None
server = ThreadedFTPServer(("::1" if ipv6 else "127.0.0.1", port), Handler)
print("fingerprint", hashlib.sha256(der).hexdigest(), flush=True)
server.serve_forever()
