#!/usr/bin/env bash
# Runs the VNC viewer (src/Network/RemoteDesktop/Vnc) against a real VNC server on loopback: QEMU's, serving the screen of a machine that has
# only its BIOS. Covers no authentication, VNC authentication (good and wrong password), VeNCrypt X509None and X509Vnc with a CA made here by
# openssl (and without the CA: the identity question), every encoding on its own (each must give the same picture, which must not be black),
# 16 and 8 bits per pixel, the server changing the desktop's size while the viewer watches, and keys: Ctrl+Alt+2 to QEMU's monitor console and
# "stop" typed there, which must pause the machine. Needs qemu-system-x86_64, openssl and python3. Not part of run_host_tests.sh.
# Usage: tests/vnc_live.sh
set -uo pipefail
cd "$(dirname "$0")/.."
for tool in qemu-system-x86_64 openssl python3; do command -v $tool >/dev/null || { echo "skipped: needs $tool"; exit 0; }; done
work=${TMPDIR:-/tmp}/tcos-vnc-live
mkdir -p "$work"
rm -f "$work"/*.ppm
tool=$work/RemoteLive
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -I src -I tests -Wall -Wextra -Wno-unused-parameter tests/RemoteLive.cpp tests/KernelStubs.cpp src/Kernel/Sync.cpp \
  src/FileSystem/FileSystemTypes.cpp src/Network/RemoteDesktop/RemoteSession.cpp src/Network/RemoteDesktop/RemoteKeys.cpp src/Network/RemoteDesktop/Vnc/*.cpp \
  src/Network/Tls/TlsSocket.cpp src/Network/Tls/TlsKeys.cpp src/Network/Tls/TlsCertificate.cpp src/Network/Tls/TlsClientKey.cpp src/Network/Tls/TlsSession.cpp src/Crypto/*.cpp \
  src/Media/Zlib.cpp src/Hardware/VideoCodec/Software/Jpeg*.cpp src/Hardware/VideoCodec/VideoFrameBuffer.cpp src/Hardware/VideoCodec/VideoTypes.cpp \
  src/Hardware/VideoCodec/ColorConvert.cpp src/Hardware/Keyboard/KeyCodes.cpp src/Network/ServerNetwork.cpp src/Network/Checksum.cpp src/Network/NetworkStack.cpp \
  src/Network/NetworkStackIpv6.cpp src/Network/EgressQueue.cpp src/Network/NetworkStackSet.cpp src/Network/PhysicalRoute.cpp src/Network/Ip/*.cpp src/Network/Link/*.cpp \
  src/Network/Udp/*.cpp src/Network/Tcp/*.cpp src/Network/Dhcp/*.cpp src/Network/Dns/*.cpp -o "$tool" || exit 1

# A CA and a server certificate for "localhost", as QEMU's tls-creds-x509 wants them (ca-cert.pem, server-cert.pem, server-key.pem).
pki=$work/pki
rm -rf "$pki"; mkdir -p "$pki"
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout "$pki/ca-key.pem" -out "$pki/ca-cert.pem" -days 30 -subj "/CN=TCOS VNC test CA" \
  -addext basicConstraints=critical,CA:TRUE -addext keyUsage=critical,keyCertSign,cRLSign 2>/dev/null
openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -keyout "$pki/server-key.pem" -out "$pki/server.csr" -subj "/CN=localhost" 2>/dev/null
printf 'subjectAltName=DNS:localhost\nextendedKeyUsage=serverAuth\nkeyUsage=critical,digitalSignature\n' > "$pki/ext.cnf"
openssl x509 -req -in "$pki/server.csr" -CA "$pki/ca-cert.pem" -CAkey "$pki/ca-key.pem" -CAcreateserial -out "$pki/server-cert.pem" -days 30 -extfile "$pki/ext.cnf" 2>/dev/null

display=$((30 + RANDOM % 60))
port=$((5900 + display))
qmp=$work/qmp.sock
pid=
trap '[ -n "$pid" ] && kill $pid 2>/dev/null; wait 2>/dev/null' EXIT

# qmp COMMAND-JSON...: runs QMP commands, prints each answer on a line.
qmp() {
  python3 - "$qmp" "$@" <<'PY'
import json, socket, sys
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); f = s.makefile('rw')
def answer():
    while True:
        m = json.loads(f.readline())
        if 'return' in m or 'error' in m: return m
f.readline(); f.write('{"execute":"qmp_capabilities"}\n'); f.flush(); answer()
for c in sys.argv[2:]:
    f.write(c + '\n'); f.flush(); print(json.dumps(answer()))
PY
}
# start_qemu VNC-OPTIONS [QEMU-ARGS...]
start_qemu() {
  [ -n "$pid" ] && { kill $pid 2>/dev/null; wait $pid 2>/dev/null; }
  rm -f "$qmp"
  qemu-system-x86_64 -nodefaults -vga std -display none -monitor vc -m 64 -vnc "127.0.0.1:$display$1" -qmp "unix:$qmp,server=on,wait=off" "${@:2}" \
    >"$work/qemu.log" 2>&1 &
  pid=$!
  for _ in $(seq 50); do [ -S "$qmp" ] && break; sleep 0.1; done
}
# The BIOS's last screen ("No bootable device"), then the machine paused so the picture stays the same.
boot_and_pause() { sleep 4; qmp '{"execute":"stop"}' >/dev/null; sleep 0.5; }

pass=0; fail=0
# run NAME EXPECT-REGEX ARGS...   (EXPECT is matched against the tool's output, which must also show no sanitizer report)
run() {
  local name=$1 expect=$2; shift 2
  local out; out=$(timeout 90 "$tool" vnc "$@" 2>&1)
  if echo "$out" | tr '\n' ' ' | grep -Eq "$expect" && ! echo "$out" | grep -q "runtime error\|AddressSanitizer"; then pass=$((pass + 1)); echo "ok   $name"
  else fail=$((fail + 1)); echo "FAIL $name"; echo "$out" | sed 's/^/     /' | head -12; fi
  last_output=$out
}
check() { if eval "$2"; then pass=$((pass + 1)); echo "ok   $1"; else fail=$((fail + 1)); echo "FAIL $1"; fi; }
not_black() { python3 -c "
import sys
d = open(sys.argv[1], 'rb').read(); h = d.split(b'\n', 3); px = h[3]
sys.exit(0 if len(px) > 0 and sum(1 for b in px if b > 40) > 1000 else 1)" "$1"; }

# --- no authentication: every encoding gives the same picture
start_qemu ""
boot_and_pause
H="127.0.0.1 $port"
for e in raw copyrect rre hextile zlib zrle tight; do
  run "encoding $e" "connected: RFB 3.8; No authentication.*updates [1-9].*picture written.*ended by the viewer" $H --encodings $e --ppm "$work/$e.ppm"
  echo "$last_output" | grep -q "^updates.* $e\b" || echo "     (QEMU sent no $e rectangle: it does not have that encoding and fell back to raw)"
done
check "picture not black" "not_black $work/raw.ppm"
for e in copyrect rre hextile zlib zrle tight; do check "$e picture identical to raw" "cmp -s $work/raw.ppm $work/$e.ppm"; done
run "default encodings (tight, JPEG allowed)" "connected: RFB 3.8.*picture written" $H --ppm "$work/default.ppm"
run "16 bits per pixel" "picture written" $H --depth 16 --encodings zrle --ppm "$work/d16.ppm"
run "8 bits per pixel" "picture written" $H --depth 8 --encodings hextile --ppm "$work/d8.ppm"
check "16-bit picture not black" "not_black $work/d16.ppm"

# --- the server changes its size while the viewer watches (the placeholder screen, then the BIOS's text mode)
start_qemu "" -S
( sleep 2; qmp '{"execute":"cont"}' >/dev/null ) &
run "server-side resize" "size 720x400 .*desktopsize" $H --settle 3000 --ppm "$work/resized.ppm"
echo "$last_output" | grep -q "^size 720x400" && { pass=$((pass + 1)); echo "ok   new size 720x400"; } || { fail=$((fail + 1)); echo "FAIL new size 720x400"; echo "$last_output" | grep "^size\|^updates"; }

# --- keys: Ctrl+Alt+2 to the monitor console, "stop" typed there
start_qemu ""
sleep 3
run "keys typed" "typed" $H --keys '{ctrl-alt-2}stop\n' --ppm "$work/monitor.ppm"
check "the machine was stopped by the keys" "qmp '{\"execute\":\"query-status\"}' | grep -q '\"running\": false'"
check "monitor picture not the BIOS's" "! cmp -s $work/raw.ppm $work/monitor.ppm"
run "resize request" "resize to 1024x768" $H --resize 1024x768

# --- VNC authentication
start_qemu ",password=on"
qmp '{"execute":"change-vnc-password","arguments":{"password":"s3cret"}}' >/dev/null
boot_and_pause
run "VNC authentication" "connected: RFB 3.8; VNC authentication, not encrypted.*picture written" $H --password s3cret --encodings zrle --ppm "$work/auth.ppm"
check "picture after authentication not black" "not_black $work/auth.ppm"
run "wrong password" "asked for a password \(refused\).*ended:" $H --password wrong
run "no password" "asked for a password.*ended:" $H

# --- VeNCrypt with X.509
start_qemu ",tls-creds=tls0" -object "tls-creds-x509,id=tls0,dir=$pki,endpoint=server,verify-peer=off"
boot_and_pause
run "VeNCrypt X509None, CA trusted" "connected: RFB 3.8; TLS 1\.[23], VeNCrypt X509None.*picture written" localhost $port --ca "$pki/ca-cert.pem" --encodings tight --ppm "$work/tls.ppm"
check "picture over TLS identical" "cmp -s $work/tls.ppm $work/tight.ppm || cmp -s $work/tls.ppm $work/raw.ppm"
run "VeNCrypt, unknown CA: the question, accepted" "identity question.*accepted.*connected" localhost $port --accept-identity
run "VeNCrypt, unknown CA: refused" "identity question.*refused.*ended:" localhost $port
start_qemu ",tls-creds=tls0,password=on" -object "tls-creds-x509,id=tls0,dir=$pki,endpoint=server,verify-peer=off"
qmp '{"execute":"change-vnc-password","arguments":{"password":"tlspw"}}' >/dev/null
boot_and_pause
run "VeNCrypt X509Vnc" "connected: RFB 3.8; TLS 1\.[23], VeNCrypt X509Vnc.*picture written" localhost $port --ca "$pki/ca-cert.pem" --password tlspw --ppm "$work/tlsvnc.ppm"
run "VeNCrypt X509Vnc, wrong password" "refused.*ended:" localhost $port --ca "$pki/ca-cert.pem" --password nope

run "nothing listening" "ended: " 127.0.0.1 1
echo "passed $pass, failed $fail"
[ $fail -eq 0 ]
