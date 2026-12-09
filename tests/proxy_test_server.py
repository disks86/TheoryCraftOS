#!/usr/bin/env python3
# A small proxy for testing, on 127.0.0.1: SOCKS5 (RFC 1928; with --user/--password it insists on the user name and password of RFC 1929),
# SOCKS4a, and HTTP CONNECT (with --user/--password it wants "Proxy-Authorization: Basic") on the same port, told apart by the first byte.
# Prints "listening" once it does, and one line "CONNECT host port" for every connection it makes, so that a test can see what went through it.
# Usage: proxy_test_server.py PORT [--user U --password P]
import base64, select, socket, sys, threading

port = int(sys.argv[1])
user = sys.argv[sys.argv.index("--user") + 1] if "--user" in sys.argv else None
password = sys.argv[sys.argv.index("--password") + 1] if "--password" in sys.argv else None

def read_exact(s, n):
    data = b""
    while len(data) < n:
        chunk = s.recv(n - len(data))
        if not chunk: raise EOFError
        data += chunk
    return data

def relay(a, b):
    try:
        while True:
            ready, _, _ = select.select([a, b], [], [])
            for s in ready:
                data = s.recv(65536)
                if not data: return
                (b if s is a else a).sendall(data)
    except OSError:
        pass
    finally:
        a.close(); b.close()

def reach(host, target_port):
    print("CONNECT", host, target_port, flush=True)
    return socket.create_connection((host, target_port), timeout=10)

def socks5(c):
    methods = read_exact(c, read_exact(c, 1)[0])
    if user is not None:
        if 2 not in methods: c.sendall(b"\x05\xff"); return
        c.sendall(b"\x05\x02")
        read_exact(c, 1)
        name = read_exact(c, read_exact(c, 1)[0]).decode()
        secret = read_exact(c, read_exact(c, 1)[0]).decode()
        if name != user or secret != password: c.sendall(b"\x01\x01"); return
        c.sendall(b"\x01\x00")
    else:
        if 0 not in methods: c.sendall(b"\x05\xff"); return
        c.sendall(b"\x05\x00")
    version, command, _, kind = read_exact(c, 4)
    if kind == 1: host = socket.inet_ntop(socket.AF_INET, read_exact(c, 4))
    elif kind == 4: host = socket.inet_ntop(socket.AF_INET6, read_exact(c, 16))
    elif kind == 3: host = read_exact(c, read_exact(c, 1)[0]).decode()
    else: c.sendall(b"\x05\x08\x00\x01" + bytes(6)); return
    target_port = int.from_bytes(read_exact(c, 2), "big")
    if command != 1: c.sendall(b"\x05\x07\x00\x01" + bytes(6)); return
    try:
        t = reach(host, target_port)
    except socket.gaierror:
        c.sendall(b"\x05\x04\x00\x01" + bytes(6)); return
    except OSError:
        c.sendall(b"\x05\x05\x00\x01" + bytes(6)); return
    c.sendall(b"\x05\x00\x00\x01" + bytes(6))
    relay(c, t)

def socks4(c):
    command = read_exact(c, 1)[0]
    target_port = int.from_bytes(read_exact(c, 2), "big")
    address = read_exact(c, 4)
    def text():
        out = b""
        while True:
            b = read_exact(c, 1)
            if b == b"\x00": return out.decode()
            out += b
    text()   # the user id
    host = text() if address[:3] == b"\x00\x00\x00" and address[3] != 0 else socket.inet_ntop(socket.AF_INET, address)
    if command != 1: c.sendall(b"\x00\x5b" + bytes(6)); return
    try:
        t = reach(host, target_port)
    except OSError:
        c.sendall(b"\x00\x5b" + bytes(6)); return
    c.sendall(b"\x00\x5a" + bytes(6))
    relay(c, t)

def http(c, first):
    head = first
    while b"\r\n\r\n" not in head:
        chunk = c.recv(4096)
        if not chunk: return
        head += chunk
    lines = head.split(b"\r\n")
    parts = lines[0].decode().split()
    if len(parts) != 3 or parts[0] != "CONNECT": c.sendall(b"HTTP/1.1 405 Method Not Allowed\r\n\r\n"); return
    if user is not None:
        wanted = b"Basic " + base64.b64encode(("%s:%s" % (user, password)).encode())
        given = [l.split(b":", 1)[1].strip() for l in lines[1:] if l.lower().startswith(b"proxy-authorization:")]
        if not given or given[0] != wanted:
            c.sendall(b"HTTP/1.1 407 Proxy Authentication Required\r\nProxy-Authenticate: Basic realm=\"test\"\r\nContent-Length: 0\r\n\r\n"); return
    host, _, target_port = parts[1].rpartition(":")
    host = host.strip("[]")
    try:
        t = reach(host, int(target_port))
    except OSError:
        c.sendall(b"HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n"); return
    c.sendall(b"HTTP/1.1 200 Connection established\r\n\r\n")
    relay(c, t)

def serve(c):
    try:
        first = read_exact(c, 1)
        if first == b"\x05": socks5(c)
        elif first == b"\x04": socks4(c)
        else: http(c, first)
    except (EOFError, OSError, ValueError):
        pass
    finally:
        try: c.close()
        except OSError: pass

listener = socket.socket()
listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
listener.bind(("127.0.0.1", port))
listener.listen(32)
print("listening", flush=True)
while True:
    c, _ = listener.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
