#!/usr/bin/env python3
# A NAT router's port mapping services on the loopback interface, for tests/ftps_live.sh: PCP (RFC 6887) and NAT-PMP (RFC 6886) on one
# UDP port, and a small UPnP Internet Gateway Device (SSDP search answers on another UDP port, the description and the WANIPConnection
# control URL over HTTP). A mapping is real: the gateway listens on the external port (on 127.0.0.1, which is also the "external address"
# it reports) and passes every connection on to the internal port, so that an FTP server's active-mode connection to the address and port
# the client advertised arrives at the client through here. Every mapping, removal and forwarded connection is one line in the log.
# Usage: portmap_test_gateway.py PMP_PORT SSDP_PORT HTTP_PORT LOG [--no-pcp] [--no-natpmp] [--no-upnp] [--igd2] [--refuse]
#   --no-pcp: PCP requests are answered the way a NAT-PMP only router does (version 0, result 1); --no-natpmp: NAT-PMP requests are
#   answered with PCP's UNSUPP_VERSION; both: the port is silent. --no-upnp: no SSDP answers and no HTTP server.
#   --igd2: WANIPConnection:2 with AddAnyPortMapping. --refuse: every mapping request is refused (NOT_AUTHORIZED, 2, 606).
import re, socket, struct, sys, threading, time

pmp_port, ssdp_port, http_port, log_path = int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
flags = set(sys.argv[5:])
has_pcp, has_natpmp, has_upnp = "--no-pcp" not in flags, "--no-natpmp" not in flags, "--no-upnp" not in flags
igd2, refuse = "--igd2" in flags, "--refuse" in flags
HOST = "127.0.0.1"
started = time.time()
lock = threading.Lock()
mappings = {}   # external port -> (listening socket, internal port, PCP nonce or None)

def log(line):
    with lock:
        with open(log_path, "a") as f:
            f.write(line + "\n")

def epoch():
    return int(time.time() - started)

def pump(a, b):
    try:
        while True:
            data = a.recv(65536)
            if not data:
                break
            b.sendall(data)
    except OSError:
        pass
    try:
        b.shutdown(socket.SHUT_WR)
    except OSError:
        pass

def forward(listener, external, internal):
    while True:
        try:
            outer, _ = listener.accept()
        except OSError:
            return
        log("FORWARD %d %d" % (external, internal))
        try:
            inner = socket.create_connection((HOST, internal), timeout=5)
            inner.settimeout(None)
        except OSError:
            outer.close()
            continue
        threading.Thread(target=pump, args=(outer, inner), daemon=True).start()
        threading.Thread(target=pump, args=(inner, outer), daemon=True).start()

# Maps `wanted` (or, when that cannot be listened on, here always for the port the client itself listens on, any free port unless
# `exact`) to `internal`. The external port, or 0.
def add_mapping(protocol, internal, wanted, nonce=None, exact=False):
    with lock:
        for external, (_, port, owner) in mappings.items():
            if port == internal and (nonce is None or owner == nonce):
                break
        else:
            external = None
    if external is not None:
        log("RENEW %s %d %d" % (protocol, external, internal))
        return external
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        listener.bind((HOST, wanted))
    except OSError:
        if exact:
            listener.close()
            return 0
        listener.bind((HOST, 0))
    listener.listen(8)
    external = listener.getsockname()[1]
    with lock:
        mappings[external] = (listener, internal, nonce)
    threading.Thread(target=forward, args=(listener, external, internal), daemon=True).start()
    log("MAP %s %d %d" % (protocol, external, internal))
    return external

# Removes the mapping to `internal` (or the one at `external`). False: there was none.
def remove_mapping(protocol, internal=None, external=None, nonce=None):
    with lock:
        found = [e for e, (_, port, owner) in mappings.items() if (e == external if external is not None else port == internal) and (nonce is None or owner is None or owner == nonce)]
        gone = [(e, mappings.pop(e)) for e in found]
    for e, (listener, port, _) in gone:
        try:
            listener.shutdown(socket.SHUT_RDWR)   # (wakes the thread in accept())
        except OSError:
            pass
        listener.close()
        log("UNMAP %s %d %d" % (protocol, e, port))
    return bool(gone)

MAPPED_LOOPBACK = b"\0" * 10 + b"\xff\xff" + socket.inet_aton(HOST)

def pcp_header(opcode, result, lifetime):
    return struct.pack("!BBBBII", 2, 0x80 | opcode, 0, result, lifetime, epoch()) + b"\0" * 12

def on_pmp(data):
    if len(data) < 2:
        return None
    version, opcode = data[0], data[1]
    if version == 2:   # PCP
        if not has_pcp:
            return struct.pack("!BBHI", 0, 0x80, 1, epoch()) if has_natpmp else None   # (as RFC 6886 3.5 has a NAT-PMP router answer)
        if opcode & 0x80 or len(data) < 24 or len(data) > 1100 or len(data) % 4:
            return None
        lifetime = struct.unpack("!I", data[4:8])[0]
        if opcode == 0:   # ANNOUNCE
            return pcp_header(0, 0, 0)
        if opcode != 1:
            return pcp_header(opcode & 0x7F, 4, 30) + data[24:]   # UNSUPP_OPCODE
        if len(data) < 60:
            return pcp_header(1, 3, 30) + data[24:]   # MALFORMED_REQUEST
        nonce, protocol = data[24:36], data[36]
        internal, wanted = struct.unpack("!HH", data[40:44])
        if len(data) > 60:
            return pcp_header(1, 5, 30) + data[24:]   # UNSUPP_OPTION (none are known here)
        if data[8:24] != MAPPED_LOOPBACK:
            return pcp_header(1, 12, 30) + data[24:]   # ADDRESS_MISMATCH
        if protocol != 6:
            return pcp_header(1, 6, 30) + data[24:]   # UNSUPP_PROTOCOL
        if lifetime == 0:
            remove_mapping("pcp", internal=internal, nonce=nonce)
            return pcp_header(1, 0, 0) + nonce + struct.pack("!BxxxHH", 6, internal, 0) + b"\0" * 16
        if refuse:
            return pcp_header(1, 2, 30) + data[24:]   # NOT_AUTHORIZED
        external = add_mapping("pcp", internal, wanted, nonce)
        return pcp_header(1, 0, min(lifetime, 7200)) + nonce + struct.pack("!BxxxHH", 6, internal, external) + MAPPED_LOOPBACK
    if version == 0:   # NAT-PMP
        if not has_natpmp:
            return pcp_header(0, 1, 30)[:24] if has_pcp else None   # UNSUPP_VERSION
        if opcode == 0:
            return struct.pack("!BBHI", 0, 0x80, 0, epoch()) + socket.inet_aton(HOST)
        if opcode not in (1, 2) or len(data) < 12:
            return struct.pack("!BBHI", 0, 0x80 | (opcode & 0x7F), 5, epoch())   # unsupported opcode
        internal, wanted, lifetime = struct.unpack("!HHI", data[4:12])
        if opcode != 2:
            return struct.pack("!BBHIHHI", 0, 0x80 | opcode, 3, epoch(), internal, 0, 0)   # (TCP only here: network failure)
        if lifetime == 0:
            remove_mapping("natpmp", internal=internal)
            return struct.pack("!BBHIHHI", 0, 0x82, 0, epoch(), internal, 0, 0)
        if refuse:
            return struct.pack("!BBHIHHI", 0, 0x82, 2, epoch(), internal, 0, 0)
        external = add_mapping("natpmp", internal, wanted)
        return struct.pack("!BBHIHHI", 0, 0x82, 0, epoch(), internal, external, min(lifetime, 7200))
    return struct.pack("!BBHI", 0, 0x80, 1, epoch()) if has_natpmp else None

def serve_pmp():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind((HOST, pmp_port))
    while True:
        data, sender = s.recvfrom(2048)
        answer = on_pmp(data)
        if answer:
            s.sendto(answer, sender)

WAN = "urn:schemas-upnp-org:service:WANIPConnection:%d" % (2 if igd2 else 1)
IGD = "urn:schemas-upnp-org:device:InternetGatewayDevice:%d" % (2 if igd2 else 1)

def serve_ssdp():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind((HOST, ssdp_port))
    while True:
        data, sender = s.recvfrom(2048)
        text = data.decode("latin-1")
        target = re.search(r"\r\nST:\s*([^\r]*)\r\n", text, re.I)
        if not text.startswith("M-SEARCH * HTTP/1.1\r\n") or '"ssdp:discover"' not in text or not target:
            continue
        if target.group(1) not in (IGD, "upnp:rootdevice", "ssdp:all", WAN):
            continue
        answer = ("HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=120\r\nST: %s\r\nUSN: uuid:7f3a8a52-0000-4000-8000-000000000001::%s\r\nEXT:\r\n"
                  "SERVER: Test/1.0 UPnP/1.1 portmap_test_gateway/1.0\r\nLOCATION: http://%s:%d/rootDesc.xml\r\n\r\n") % (target.group(1), target.group(1), HOST, http_port)
        s.sendto(answer.encode(), sender)

def description():
    v = 2 if igd2 else 1
    return ('<?xml version="1.0"?>\n<root xmlns="urn:schemas-upnp-org:device-1-0"><specVersion><major>1</major><minor>0</minor></specVersion>'
            '<device><deviceType>%s</deviceType><friendlyName>Test gateway</friendlyName><deviceList><device>'
            '<deviceType>urn:schemas-upnp-org:device:WANDevice:%d</deviceType><deviceList><device>'
            '<deviceType>urn:schemas-upnp-org:device:WANConnectionDevice:%d</deviceType><serviceList><service><serviceType>%s</serviceType>'
            '<serviceId>urn:upnp-org:serviceId:WANIPConn1</serviceId><controlURL>/ctl/IPConn</controlURL><eventSubURL>/evt/IPConn</eventSubURL>'
            '<SCPDURL>/WANIPCn.xml</SCPDURL></service></serviceList></device></deviceList></device></deviceList></device></root>\n') % (IGD, v, v, WAN)

def soap_done(action, arguments=""):
    return 200, ('<?xml version="1.0"?>\n<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
                 's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body><u:%sResponse xmlns:u="%s">%s</u:%sResponse></s:Body></s:Envelope>\n') % (action, WAN, arguments, action)

def soap_fault(code):
    return 500, ('<?xml version="1.0"?>\n<s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
                 's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body><s:Fault><faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring>'
                 '<detail><UPnPError xmlns="urn:schemas-upnp-org:control-1-0"><errorCode>%d</errorCode><errorDescription>Error</errorDescription></UPnPError></detail>'
                 '</s:Fault></s:Body></s:Envelope>\n') % code

def argument(body, name):
    found = re.search(r"<%s>([^<]*)</%s>" % (name, name), body)
    return found.group(1).strip() if found else None

def number(text, limit):
    return int(text) if text is not None and text.isdigit() and int(text) <= limit else None

def on_soap(action, body):
    if action == "GetExternalIPAddress":
        return soap_done(action, "<NewExternalIPAddress>%s</NewExternalIPAddress>" % HOST)
    if action in ("AddPortMapping", "AddAnyPortMapping") and (igd2 or action == "AddPortMapping"):
        external, internal = number(argument(body, "NewExternalPort"), 65535), number(argument(body, "NewInternalPort"), 65535)
        lease = number(argument(body, "NewLeaseDuration"), 0xFFFFFFFF)
        if external is None or not internal or lease is None or argument(body, "NewEnabled") != "1" or argument(body, "NewInternalClient") is None:
            return soap_fault(402)
        if argument(body, "NewProtocol") != "TCP":
            return soap_fault(402)
        if argument(body, "NewRemoteHost") not in ("", None):
            return soap_fault(726)   # RemoteHostOnlySupportsWildcard
        if argument(body, "NewInternalClient") != HOST:
            return soap_fault(606)   # (a mapping for another machine)
        if refuse:
            return soap_fault(606)
        got = add_mapping("upnp", internal, external, exact=action == "AddPortMapping")
        if got == 0:
            return soap_fault(718)   # ConflictInMappingEntry
        return soap_done(action, "<NewReservedPort>%d</NewReservedPort>" % got if action == "AddAnyPortMapping" else "")
    if action == "DeletePortMapping":
        external = number(argument(body, "NewExternalPort"), 65535)
        if external is None or argument(body, "NewProtocol") != "TCP":
            return soap_fault(402)
        return soap_done(action) if remove_mapping("upnp", external=external) else soap_fault(714)   # NoSuchEntryInArray
    return soap_fault(401)   # Invalid Action

def serve_http_one(connection):
    try:
        connection.settimeout(5)
        request = b""
        while b"\r\n\r\n" not in request:
            more = connection.recv(65536)
            if not more:
                return
            request += more
        head, body = request.split(b"\r\n\r\n", 1)
        head = head.decode("latin-1")
        length = re.search(r"\r\nContent-Length:\s*(\d+)", head, re.I)
        while length and len(body) < int(length.group(1)):
            more = connection.recv(65536)
            if not more:
                return
            body += more
        line = head.split("\r\n", 1)[0]
        status, text = 404, ""
        if line == "GET /rootDesc.xml HTTP/1.1":
            status, text = 200, description()
        elif line == "POST /ctl/IPConn HTTP/1.1":
            action = re.search(r'\r\nSOAPAction:\s*"([^"#]*)#([^"]*)"', head, re.I)
            status, text = on_soap(action.group(2), body.decode("utf-8", "replace")) if action and action.group(1) == WAN else soap_fault(401)
        reason = {200: "OK", 404: "Not Found", 500: "Internal Server Error"}[status]
        payload = text.encode()
        connection.sendall(("HTTP/1.1 %d %s\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nConnection: close\r\nContent-Length: %d\r\n\r\n" % (status, reason, len(payload))).encode() + payload)
    except OSError:
        pass
    finally:
        connection.close()

def serve_http():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind((HOST, http_port))
    s.listen(16)
    while True:
        connection, _ = s.accept()
        threading.Thread(target=serve_http_one, args=(connection,), daemon=True).start()

if has_pcp or has_natpmp:
    threading.Thread(target=serve_pmp, daemon=True).start()
if has_upnp:
    threading.Thread(target=serve_ssdp, daemon=True).start()
    threading.Thread(target=serve_http, daemon=True).start()
log("READY")
while True:
    time.sleep(3600)
