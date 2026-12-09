#!/usr/bin/env python3
# Talks to the SSH agent at $SSH_AUTH_SOCK (the kernel's SshAgent behind `SftpLive agent-serve`, see tests/sftp_live.sh) the way other
# programs do, to check its protocol against implementations that are not ours:
#   - paramiko's agent client lists the keys and has data signed; every signature is verified with paramiko's own key classes;
#   - keys made here with the cryptography package are added in the wire form written out by hand below (draft-miller-ssh-agent 4.2), sign,
#     and their signatures are verified with cryptography; a lifetime, removal, the lock and the extension query are gone through.
# Usage: ssh_agent_interop.py KEYS_EXPECTED      (how many keys the agent holds at the start). Prints one line per check; exit 0 if all pass.
import os
import socket
import struct
import sys
import time

import paramiko
from paramiko.message import Message
from cryptography.exceptions import InvalidSignature, UnsupportedAlgorithm
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives import serialization as ser
from cryptography.hazmat.primitives.asymmetric import ec, ed25519, padding, rsa, utils

failed = 0
passed = 0


def check(name, good):
    global failed, passed
    if good:
        passed += 1
        print("ok   agent interop: " + name)
    else:
        failed += 1
        print("FAIL agent interop: " + name)


def string(b):
    return struct.pack(">I", len(b)) + b


def mpint(n):
    b = n.to_bytes((n.bit_length() + 8) // 8, "big") if n else b""   # (a leading zero byte whenever the top bit would be set)
    return string(b)


class Raw:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.settimeout(20)
        self.s.connect(path)

    def exactly(self, n):
        out = b""
        while len(out) < n:
            piece = self.s.recv(n - len(out))
            if not piece:
                raise EOFError("the agent closed the connection")
            out += piece
        return out

    def call(self, body):
        self.s.sendall(string(body))
        (n,) = struct.unpack(">I", self.exactly(4))
        return self.exactly(n)


def take_string(b, at):
    (n,) = struct.unpack(">I", b[at:at + 4])
    return b[at + 4:at + 4 + n], at + 4 + n


def identities(raw):
    reply = raw.call(b"\x0b")
    if reply[:1] != b"\x0c":
        return None
    (count,) = struct.unpack(">I", reply[1:5])
    at, out = 5, []
    for _ in range(count):
        blob, at = take_string(reply, at)
        comment, at = take_string(reply, at)
        out.append((blob, comment))
    return out if at == len(reply) else None


def signature(raw, blob, data, flags):
    reply = raw.call(b"\x0d" + string(blob) + string(data) + struct.pack(">I", flags))
    if reply[:1] != b"\x0e":
        return None, None
    whole, _ = take_string(reply, 1)
    kind, at = take_string(whole, 0)
    body, _ = take_string(whole, at)
    return kind, body


def main():
    expected = int(sys.argv[1])
    path = os.environ["SSH_AUTH_SOCK"]
    data = b"what a server would have a client sign \x00\x01\x02"

    # --- paramiko's client
    agent = paramiko.Agent()
    keys = agent.get_keys()
    check("paramiko lists %d keys" % expected, len(keys) == expected)
    for key in keys:
        name = key.get_name()
        public = paramiko.PKey.from_type_string(name, key.asbytes())
        for algorithm in (["rsa-sha2-512", "rsa-sha2-256", "ssh-rsa"] if name == "ssh-rsa" else [name]):
            signed = key.sign_ssh_data(data, algorithm)
            kind = Message(signed).get_text() if signed else ""
            if algorithm == "ssh-rsa":   # paramiko no longer verifies SHA-1 signatures: the cryptography package does it
                good = bool(signed) and kind == algorithm
                if good:
                    m = Message(signed)
                    m.get_text()
                    try:
                        public.key.verify(m.get_binary(), data, padding.PKCS1v15(), hashes.SHA1())
                    except InvalidSignature:
                        good = False
                    except UnsupportedAlgorithm:   # (SHA-1 signatures are switched off in some builds of the cryptography package)
                        print("SKIP agent interop: an ssh-rsa (SHA-1) signature cannot be verified here")
                        continue
            else:
                good = bool(signed) and kind == algorithm and public.verify_ssh_sig(data, Message(signed)) and not public.verify_ssh_sig(data + b"!", Message(signed))
            check("paramiko: a %s key signs as %s and the signature verifies" % (name, algorithm), good)
    agent.close()

    # --- keys made here, in the wire form written out by hand
    raw = Raw(path)
    before = identities(raw)
    check("the list, read by hand", before is not None and len(before) == expected)

    ed = ed25519.Ed25519PrivateKey.generate()
    ed_seed = ed.private_bytes(ser.Encoding.Raw, ser.PrivateFormat.Raw, ser.NoEncryption())
    ed_public = ed.public_key().public_bytes(ser.Encoding.Raw, ser.PublicFormat.Raw)
    ed_blob = string(b"ssh-ed25519") + string(ed_public)
    ed_key = string(b"ssh-ed25519") + string(ed_public) + string(ed_seed + ed_public)

    r = rsa.generate_private_key(65537, 2048)
    rn = r.private_numbers()
    rsa_blob = string(b"ssh-rsa") + mpint(rn.public_numbers.e) + mpint(rn.public_numbers.n)
    rsa_key = string(b"ssh-rsa") + mpint(rn.public_numbers.n) + mpint(rn.public_numbers.e) + mpint(rn.d) + mpint(rn.iqmp) + mpint(rn.p) + mpint(rn.q)

    e = ec.generate_private_key(ec.SECP256R1())
    e_point = e.public_key().public_bytes(ser.Encoding.X962, ser.PublicFormat.UncompressedPoint)
    ec_blob = string(b"ecdsa-sha2-nistp256") + string(b"nistp256") + string(e_point)
    ec_key = string(b"ecdsa-sha2-nistp256") + string(b"nistp256") + string(e_point) + mpint(e.private_numbers().private_value)

    check("add an Ed25519 key", raw.call(b"\x11" + ed_key + string(b"ed25519 made in python")) == b"\x06")
    check("add an RSA key", raw.call(b"\x11" + rsa_key + string(b"rsa made in python")) == b"\x06")
    check("add an ECDSA key", raw.call(b"\x11" + ec_key + string(b"")) == b"\x06")
    now = identities(raw)
    check("the three are listed after the others, with their public keys and comments",
          now is not None and now[:expected] == before and now[expected:] == [(ed_blob, b"ed25519 made in python"), (rsa_blob, b"rsa made in python"), (ec_blob, b"")])

    kind, sig = signature(raw, ed_blob, data, 0)
    good = kind == b"ssh-ed25519"
    if good:
        try:
            ed.public_key().verify(sig, data)
        except InvalidSignature:
            good = False
    check("the Ed25519 key's signature verifies", good)

    for flags, name, digest in ((2, b"rsa-sha2-256", hashes.SHA256()), (4, b"rsa-sha2-512", hashes.SHA512()), (6, b"rsa-sha2-256", hashes.SHA256()), (0, b"ssh-rsa", hashes.SHA1())):
        kind, sig = signature(raw, rsa_blob, data, flags)
        good = kind == name
        if good:
            try:
                r.public_key().verify(sig, data, padding.PKCS1v15(), digest)
            except InvalidSignature:
                good = False
            except UnsupportedAlgorithm:
                print("SKIP agent interop: SHA-1 signatures cannot be verified here")
                continue
        check("the RSA key's signature with flags %d is %s and verifies" % (flags, name.decode()), good)

    kind, sig = signature(raw, ec_blob, data, 0)
    good = kind == b"ecdsa-sha2-nistp256"
    if good:
        rb, at = take_string(sig, 0)
        sb, _ = take_string(sig, at)
        try:
            e.public_key().verify(utils.encode_dss_signature(int.from_bytes(rb, "big"), int.from_bytes(sb, "big")), data, ec.ECDSA(hashes.SHA256()))
        except InvalidSignature:
            good = False
    check("the ECDSA key's signature verifies", good)

    # A private key that does not belong to its public key is not taken.
    other = ed25519.Ed25519PrivateKey.generate().private_bytes(ser.Encoding.Raw, ser.PrivateFormat.Raw, ser.NoEncryption())
    wrong = string(b"ssh-ed25519") + string(ed_public) + string(other + ed_public)
    check("remove the Ed25519 key", raw.call(b"\x12" + string(ed_blob)) == b"\x06")
    check("remove it again: failure", raw.call(b"\x12" + string(ed_blob)) == b"\x05")
    check("sign with it: failure", raw.call(b"\x0d" + string(ed_blob) + string(data) + struct.pack(">I", 0)) == b"\x05")
    check("a seed that is not the public key's: not added", raw.call(b"\x11" + wrong + string(b"mismatch")) == b"\x05" and len(identities(raw)) == expected + 2)

    # Constraints.
    check("add with a lifetime of one second", raw.call(b"\x19" + ed_key + string(b"brief") + b"\x01" + struct.pack(">I", 1)) == b"\x06" and len(identities(raw)) == expected + 3)
    time.sleep(1.3)
    check("... and it is gone after it", len(identities(raw)) == expected + 2)
    check("add with confirmation: nobody to ask, no signature",
          raw.call(b"\x19" + ed_key + string(b"asks") + b"\x02") == b"\x06" and raw.call(b"\x0d" + string(ed_blob) + string(data) + struct.pack(">I", 0)) == b"\x05")
    check("a constraint nobody knows: not added",
          raw.call(b"\x12" + string(ed_blob)) == b"\x06" and raw.call(b"\x19" + ed_key + string(b"x") + b"\xff" + string(b"nobody-knows@example.org")) == b"\x05"
          and len(identities(raw)) == expected + 2)

    # The lock.
    check("lock", raw.call(b"\x16" + string(b"python passphrase")) == b"\x06")
    check("locked: an empty list", identities(raw) == [])
    check("locked: no signature", raw.call(b"\x0d" + string(rsa_blob) + string(data) + struct.pack(">I", 2)) == b"\x05")
    check("unlock with a wrong passphrase", raw.call(b"\x17" + string(b"python passphrasf")) == b"\x05")
    time.sleep(0.3)
    check("unlock", raw.call(b"\x17" + string(b"python passphrase")) == b"\x06" and len(identities(raw)) == expected + 2)

    # The rest.
    check("extension query", raw.call(b"\x1b" + string(b"query")) == b"\x1d" + string(b"query") + string(b"query"))
    check("an extension nobody knows", raw.call(b"\x1b" + string(b"nobody-knows@example.org")) == b"\x1c")
    check("a smartcard key: failure", raw.call(b"\x14" + string(b"/usr/lib/pkcs11.so") + string(b"1234")) == b"\x05")
    check("a message nobody knows: failure", raw.call(b"\x63") == b"\x05")
    check("remove the two that are left", raw.call(b"\x12" + string(rsa_blob)) == b"\x06" and raw.call(b"\x12" + string(ec_blob)) == b"\x06" and identities(raw) == before)

    # A second connection next to the first, and paramiko once more now that the list has changed and changed back.
    second = Raw(path)
    check("a second connection", identities(second) == before and identities(raw) == before)
    agent = paramiko.Agent()
    check("paramiko lists the same keys again", [k.asbytes() for k in agent.get_keys()] == [blob for blob, _ in before])
    agent.close()

    print("agent interop: %d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
