#!/usr/bin/env bash
# Runs FtpFileSystem against a real FTPS server on loopback: pyftpdlib (installed from PyPI into a throwaway virtualenv, needs network access
# the first time) with TLS, user alice (read and write) and anonymous (read only). Covers explicit FTPS (AUTH TLS) and implicit FTPS (port 990,
# which needs a private network namespace: `unshare -rn`), certificates of both kinds and their being remembered, servers with and without MLSD,
# the login (good, wrong, anonymous, refused anonymous), listing, reading (also from the middle of a file), writing, appending, creating, renaming
# and deleting, a multi-megabyte file in both directions, modification times (listed, and set with MFMT), a certificate that waits to be
# confirmed, the security choice per server (explicit and implicit TLS forced, and plain FTP against a server without TLS: the whole list of
# checks again), active mode (the server connects back: the whole list again with and without TLS, and each mode as the fallback of the
# other), IPv6 on ::1 (passive and active, with and without TLS), Unix permissions (listed, set with SITE CHMOD and with MFF), the home
# folder, two transfers at once on two connections, a SOCKS5, SOCKS4a and HTTP CONNECT proxy (tests/proxy_test_server.py), active mode
# through a NAT router's mapped port (tests/portmap_test_gateway.py: PCP, NAT-PMP, UPnP IGD 1 and 2, a router that refuses and one that
# is silent), the address and the ports of active mode set by hand, and the failures.
# Not part of run_host_tests.sh.
# Usage: tests/ftps_live.sh
set -uo pipefail
cd "$(dirname "$0")/.."
work=${TMPDIR:-/tmp}/tcos-ftps-live
mkdir -p "$work"
venv=${TMPDIR:-/tmp}/tcos-sftp-live/venv
if [ ! -x "$venv/bin/python" ] || ! "$venv/bin/python" -c "import pyftpdlib, OpenSSL" 2>/dev/null; then
  venv=$work/venv
  if [ ! -x "$venv/bin/python" ] || ! "$venv/bin/python" -c "import pyftpdlib, OpenSSL" 2>/dev/null; then
    python3 -m venv "$venv" && "$venv/bin/pip" install --quiet paramiko pyftpdlib pyopenssl || { echo "cannot set up pyftpdlib"; exit 1; }
  fi
fi
tool=$work/FtpLive
root=$work/root
pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; wait "$p" 2>/dev/null; done; }
trap cleanup EXIT
pass=0; fail=0
check() {   # check NAME EXPECT-REGEX ARGS...
  local name=$1 expect=$2; shift 2
  local out; out=$(timeout 90 "$tool" "$@" 2>&1)
  if echo "$out" | grep -Eq "$expect"; then pass=$((pass + 1)); echo "ok   $name"; else fail=$((fail + 1)); echo "FAIL $name"; echo "$out" | sed 's/^/     /' | head -6; fi
}
start_server() {   # start_server PORT ARGS... ; sets $fingerprint
  local port=$1; shift
  "$venv/bin/python" tests/ftps_test_server.py "$port" "$root" "$work/certs" "$@" >"$work/server-$port.log" 2>&1 &
  pids+=($!)
  for _ in $(seq 40); do grep -q fingerprint "$work/server-$port.log" 2>/dev/null && break; sleep 0.25; done
  fingerprint=$(awk '/fingerprint/ {print $2}' "$work/server-$port.log")
}
stop_server() { kill "${pids[-1]}" 2>/dev/null; wait "${pids[-1]}" 2>/dev/null; pids=("${pids[@]:0:${#pids[@]}-1}"); }

reset_root() {
  rm -rf "$root"; mkdir -p "$root/sub"
  echo "hello ftps" > "$root/hello.txt"
  echo nested > "$root/sub/inner.txt"
  head -c 3000000 /dev/urandom > "$work/big.bin"
}

# The whole list of checks for one server: $1 is the host:port, $2 "list" for a server without MLSD and MFMT; $SEC is added to every command.
suite() {
  local S=/$1 U="--user alice --password secret ${SEC:-}"
  check "list the root"          'hello.txt 11' $U ls $S
  check "list a folder"          'inner.txt 7' $U ls $S/sub
  check "no such folder"         'FAILED.*not found' $U ls $S/nothing
  check "stat file"              'hello.txt file 11' $U stat $S/hello.txt
  check "stat folder"            'sub directory' $U stat $S/sub
  check "stat missing"           'FAILED.*not found' $U stat $S/missing
  check "read"                   'hello ftps' $U cat $S/hello.txt
  check "read nested"            'nested' $U cat $S/sub/inner.txt
  check "read a folder"          'FAILED.*(is a directory|not found)' $U cat $S/sub
  check "read from the middle"   '^ftps$' $U range $S/hello.txt 6 4
  check "write new file"         'wrote 12 bytes' $U write $S/new.txt "first write."
  check "read it back"           'first write\.' $U cat $S/new.txt
  check "rewrite shorter"        'wrote 5 bytes' $U write $S/new.txt "again"
  check "read rewritten"         '^again$' $U cat $S/new.txt
  check "append"                 'wrote 5 bytes' $U append $S/new.txt "-more"
  check "read appended"          'again-more' $U cat $S/new.txt
  check "truncate to zero"       '^$' $U truncate $S/new.txt 0
  check "empty now"              'new.txt file 0' $U stat $S/new.txt
  check "truncate elsewhere"     'FAILED.*unsupported' $U truncate $S/hello.txt 3
  check "mkdir"                  '^$' $U mkdir $S/made
  check "mkdir again"            'FAILED.*already exists' $U mkdir $S/made
  check "put 3 MB"               'wrote 3000000 bytes' $U put $S/made/big.bin "$work/big.bin"
  check "stat big"               'big.bin file 3000000' $U stat $S/made/big.bin
  "$tool" $U cat $S/made/big.bin > "$work/big.back" 2>/dev/null
  if cmp -s "$work/big.bin" "$work/big.back"; then pass=$((pass + 1)); echo "ok   get 3 MB, identical"; else fail=$((fail + 1)); echo "FAIL get 3 MB, identical"; fi
  cmp -s "$work/big.bin" "$root/made/big.bin" && { pass=$((pass + 1)); echo "ok   3 MB on the server's disk"; } || { fail=$((fail + 1)); echo "FAIL 3 MB on the server's disk"; }
  "$tool" $U range $S/made/big.bin 1234567 100000 > "$work/range.back" 2>/dev/null
  if cmp -s "$work/range.back" <(tail -c +1234568 "$work/big.bin" | head -c 100000); then pass=$((pass + 1)); echo "ok   read from the middle of a big file"; else fail=$((fail + 1)); echo "FAIL read from the middle of a big file"; fi
  check "rename"                 '^$' $U mv $S/made/big.bin $S/made/moved.bin
  check "listing after rename"   'moved.bin 3000000' $U ls $S/made
  check "rename onto existing"   'FAILED.*already exists' $U mv $S/hello.txt $S/new.txt
  check "remove non-empty folder" 'FAILED.*not empty' $U rm $S/made
  check "remove file"            '^$' $U rm $S/made/moved.bin
  check "remove folder"          '^$' $U rm $S/made
  check "gone"                   'FAILED.*not found' $U stat $S/made
  check "remove missing"         'FAILED.*not found' $U rm $S/made
  check "unicode name"           'wrote 3 bytes' $U write "$S/café €.txt" abc
  check "unicode listing"        'café €.txt 3' $U ls $S
  check "name with spaces"       'wrote 3 bytes' $U write "$S/a b c.txt" abc
  check "spaces listing"         'a b c.txt 3' $U ls $S
  # Modification times.
  local recent=$(( $(date +%s) - 7200 ))
  if [ "${2:-}" = list ]; then
    # LIST says "Sep  9  2001" for an old file (the day, no time) and "Mon DD HH:MM" for a recent one (no year, no seconds), in UTC.
    check "set the time (no MFMT)"  'FAILED.*unsupported' $U touch $S/hello.txt 1000000000
    touch -d @1000000000 "$root/hello.txt"; touch -d @$recent "$root/sub/inner.txt"; touch -d @1000000000 "$root/sub"
    check "old date in a listing"   'hello.txt 11 mtime=999993600 mode=[0-7]+$' $U ls $S
    check "old date of a folder"    'sub/ 0 mtime=999993600 mode=[0-7]+$' $U ls $S
    check "old date in stat"        'hello.txt file 11 mtime=999993600' $U stat $S/hello.txt
    check "recent date in a listing" "inner.txt 7 mtime=$((recent - recent % 60)) mode=[0-7]+\$" $U ls $S/sub
    check "recent date in stat"     "inner.txt file 7 mtime=$((recent - recent % 60))" $U stat $S/sub/inner.txt
  else
    touch -d @$recent "$root/sub/inner.txt"
    check "time in a listing"       "inner.txt 7 mtime=$recent mode=[0-7]+\$" $U ls $S/sub
    check "time in stat"            "inner.txt file 7 mtime=$recent" $U stat $S/sub/inner.txt
    check "set the time"            '^$' $U touch $S/hello.txt 1000000000
    check "set time in a listing"   'hello.txt 11 mtime=1000000000 mode=[0-7]+$' $U ls $S
    check "set time in stat"        'hello.txt file 11 mtime=1000000000' $U stat $S/hello.txt
    [ "$(stat -c %Y "$root/hello.txt")" = 1000000000 ] && { pass=$((pass + 1)); echo "ok   set time on the server's disk"; } || { fail=$((fail + 1)); echo "FAIL set time on the server's disk"; }
    touch -d @1234567890 "$root/sub"   # (pyftpdlib's MFMT takes files only)
    check "folder time in a listing" 'sub/ 0 mtime=1234567890 mode=[0-7]+$' $U ls $S
    check "set time, missing file"  'FAILED.*not found' $U touch $S/missing 1000000000
  fi
  check "read-only flag: not FTP's" 'FAILED.*unsupported' $U readonly $S/hello.txt 1
}

if [ "${1:-}" = "--implicit-suite" ]; then   # (inside the network namespace)
  ip link set lo up
  g_port=990
  reset_root
  start_server 990 --implicit
  check "implicit FTPS (port 990)" 'hello.txt 11' --user alice --password secret ls /127.0.0.1:990
  suite 127.0.0.1:990
  check "implicit: certificate pinned right" 'hello.txt 11' --user alice --password secret --pin "$fingerprint" ls /127.0.0.1:990
  check "implicit: certificate pinned wrong" 'FAILED.*untrusted' --user alice --password secret --pin 0000000000000000000000000000000000000000000000000000000000000000 ls /127.0.0.1:990
  echo "$pass $fail" > "$work/implicit.result"
  exit 0
fi

g++ -std=c++20 -O1 -g -fsanitize=address,undefined -I src -I tests -Wall -Wextra -Wno-unused-parameter tests/FtpLive.cpp tests/KernelStubs.cpp src/Kernel/Sync.cpp \
  src/FileSystem/FileSystemTypes.cpp src/Network/Ftp/*.cpp src/Network/Proxy/*.cpp src/Network/ServerNetwork.cpp src/Network/NetworkStack.cpp src/Network/NetworkStackIpv6.cpp src/Network/EgressQueue.cpp src/Network/NetworkStackSet.cpp src/Network/Dhcp/*.cpp \
  src/Network/Dns/*.cpp src/Network/Ip/*.cpp src/Network/Link/*.cpp src/Network/Udp/*.cpp src/Network/Tcp/*.cpp src/Network/Checksum.cpp \
  src/Network/Tls/TlsSocket.cpp src/Network/Tls/TlsKeys.cpp src/Network/Tls/TlsCertificate.cpp src/Network/Tls/TlsSession.cpp src/Crypto/*.cpp \
  src/Network/PortMapping/*.cpp src/Network/Http/*.cpp src/Media/Brotli*.cpp src/Network/Quic/*.cpp src/Network/Tls/Tls13Client.cpp src/Presentation/Xml.cpp src/Media/Zlib.cpp -o "$tool" 2>&1 | grep -E "error" -A3
[ -x "$tool" ] || exit 1

port=$((24000 + RANDOM % 12000))
reset_root
start_server $port
S=/127.0.0.1:$port
U="--user alice --password secret"
check "login, certificate remembered" 'hello.txt 11' $U --pin "$fingerprint" ls $S
check "wrong certificate"      'FAILED.*untrusted' $U --pin 0000000000000000000000000000000000000000000000000000000000000000 ls $S
check "wrong password"         'FAILED.*login' --user alice --password wrong ls $S
check "unknown user"           'FAILED.*login' --user bob --password secret ls $S
check "anonymous list"         'hello.txt 11' ls $S
check "anonymous read"         'hello ftps' cat $S/hello.txt
check "anonymous cannot write" 'FAILED' write $S/anon.txt x
check "anonymous cannot mkdir" 'FAILED.*(denied|not possible)' mkdir $S/anon
# A certificate that has to be confirmed first: refused until it is, and what was offered is there to show.
check "ask first: not trusted yet"  'FAILED.*untrusted' $U --ask ls $S
check "ask first: what was offered" "^pending $fingerprint changed=0\$" $U --confirm ls $S
check "ask first: confirmed, works" 'hello.txt 11' $U --confirm ls $S
check "changed certificate: what was offered" "^pending $fingerprint changed=1\$" $U --pin 0000000000000000000000000000000000000000000000000000000000000000 --confirm ls $S
check "changed certificate: confirmed, works" '^hello ftps$' $U --pin 0000000000000000000000000000000000000000000000000000000000000000 --confirm cat $S/hello.txt
check "known certificate: nothing to confirm" '^hello ftps$' $U --pin "$fingerprint" --confirm cat $S/hello.txt
check "explicit TLS, forced"   'hello.txt 11' $U --security explicit ls $S
check "plain refused by a server that wants TLS" 'FAILED.*login' $U --security plain ls $S
suite 127.0.0.1:$port
stop_server

port=$((port + 1)); reset_root
start_server $port --implicit
echo "-- implicit TLS on another port than 990 (chosen for the server)"
check "implicit TLS, forced"   'hello.txt 11' $U --security implicit ls /127.0.0.1:$port
SEC="--security implicit" suite 127.0.0.1:$port
stop_server

port=$((port + 1)); reset_root
start_server $port --no-anonymous
check "anonymous refused"      'FAILED.*login required' ls /127.0.0.1:$port
stop_server

port=$((port + 1)); reset_root
start_server $port --rsa
check "RSA certificate"        'hello.txt 11' $U --pin "$fingerprint" ls /127.0.0.1:$port
stop_server

port=$((port + 1)); reset_root
start_server $port --no-mlsd
echo "-- a server without MLSD (LIST output is parsed)"
suite 127.0.0.1:$port list
stop_server

# Plain FTP: a server that knows no TLS is refused unless the caller chose "plain" for it.
port=$((port + 1)); reset_root
start_server $port --plain
echo "-- plain FTP (a server without TLS)"
S=/127.0.0.1:$port
check "plain server, automatic: refused"    'FAILED.*unsupported' $U ls $S
check "plain server, explicit TLS: refused" 'FAILED.*unsupported' $U --security explicit ls $S
check "plain server, anonymous automatic: refused" 'FAILED.*unsupported' ls $S
check "plain: login and list"   'hello.txt 11' $U --security plain ls $S
check "plain: wrong password"   'FAILED.*login failed' --user alice --password wrong --security plain ls $S
check "plain: unknown user"     'FAILED.*login failed' --user bob --password secret --security plain ls $S
check "plain: anonymous list"   'hello.txt 11' --security plain ls $S
check "plain: anonymous read"   'hello ftps' --security plain cat $S/hello.txt
check "plain: anonymous cannot write" 'FAILED' --security plain write $S/anon.txt x
SEC="--security plain" suite 127.0.0.1:$port
stop_server

port=$((port + 1)); reset_root
start_server $port --plain --no-mlsd
echo "-- plain FTP, a server without MLSD"
SEC="--security plain" suite 127.0.0.1:$port list
stop_server

port=$((port + 1)); reset_root
start_server $port --plain --no-anonymous
check "plain: anonymous refused" 'FAILED.*login required' --security plain ls /127.0.0.1:$port
stop_server

check "unreachable server"     'FAILED.*network error' $U ls /127.0.0.1:1

ok() { pass=$((pass + 1)); echo "ok   $1"; }
bad() { fail=$((fail + 1)); echo "FAIL $1"; }
logins() { grep -c "logged in" "$work/server-$1.log"; }

# Permissions, the home folder, two files at once: $1 host:port, $2 the server's port (for its log), $3 "list" without MLSD; $SEC as above.
extras() {
  local S=/$1 U="--user alice --password secret ${SEC:-}"
  check "home folder"                '^home /$' $U home $S
  chmod 644 "$root/hello.txt"; chmod 755 "$root/sub"
  check "permissions in a listing"   'hello.txt 11 mtime=[0-9]+ mode=0644$' $U ls $S
  check "permissions of a folder"    'sub/ 0 mtime=[0-9]+ mode=0755$' $U ls $S
  check "permissions in stat"        'hello.txt file 11 mtime=[0-9]+ mode=0644' $U stat $S/hello.txt
  check "chmod"                      '^$' $U chmod $S/hello.txt 640
  [ "$(stat -c %a "$root/hello.txt")" = 640 ] && ok "chmod on the server's disk" || bad "chmod on the server's disk"
  check "permissions after chmod"    'hello.txt file 11 mtime=[0-9]+ mode=0640' $U stat $S/hello.txt
  check "chmod of a folder"          '^$' $U chmod $S/sub 750
  [ "$(stat -c %a "$root/sub")" = 750 ] && ok "folder chmod on the server's disk" || bad "folder chmod on the server's disk"
  check "chmod, missing file"        'FAILED.*not found' $U chmod $S/missing 600
  check "chmod, anonymous"           'FAILED' ${SEC:-} chmod $S/hello.txt 600
  chmod 644 "$root/hello.txt"; chmod 755 "$root/sub"
  # Two files open at once, read in turns.
  head -c 2000000 /dev/urandom > "$root/one.bin"; head -c 2500000 /dev/urandom > "$root/two.bin"
  local before; before=$(logins $2)
  check "two downloads at once, two connections" '^pair 2000000 2500000$' $U --limit 2 pair $S/one.bin $S/two.bin "$work/one.back" "$work/two.back"
  cmp -s "$root/one.bin" "$work/one.back" && cmp -s "$root/two.bin" "$work/two.back" && ok "both identical" || bad "both identical"
  [ $(( $(logins $2) - before )) = 2 ] && ok "two logins for them" || bad "two logins for them ($(( $(logins $2) - before )))"
  before=$(logins $2)
  check "two downloads in turns, one connection" '^pair 2000000 2500000$' $U pair $S/one.bin $S/two.bin "$work/one.back" "$work/two.back"
  cmp -s "$root/one.bin" "$work/one.back" && cmp -s "$root/two.bin" "$work/two.back" && ok "both identical on one connection" || bad "both identical on one connection"
  [ $(( $(logins $2) - before )) = 1 ] && ok "one login for them" || bad "one login for them ($(( $(logins $2) - before )))"
  check "a folder listed while a file is written" '^interleaved 23 bytes$' $U interleave $S/sub/between.txt "first half, " "second half"
  [ "$(cat "$root/sub/between.txt")" = "first half, second half" ] && ok "every byte of it arrived" || bad "every byte of it arrived"
  rm -f "$root/one.bin" "$root/two.bin" "$root/sub/between.txt"
}

echo "-- permissions, the home folder, two transfers at once"
port=$((port + 1)); reset_root
start_server $port
extras 127.0.0.1:$port $port
echo "-- active mode with TLS (the server connects back)"
SEC="--active" suite 127.0.0.1:$port
SEC="--active" extras 127.0.0.1:$port $port
stop_server

port=$((port + 1)); reset_root
start_server $port --plain
echo "-- plain FTP: permissions, the home folder, two transfers at once; active mode"
SEC="--security plain" extras 127.0.0.1:$port $port
SEC="--security plain --active" suite 127.0.0.1:$port
SEC="--security plain --active" extras 127.0.0.1:$port $port
stop_server

port=$((port + 1)); reset_root
start_server $port --plain --no-mlsd
echo "-- permissions from LIST; active mode without MLSD"
SEC="--security plain" extras 127.0.0.1:$port $port
SEC="--security plain --active" suite 127.0.0.1:$port list
stop_server

# Each mode as the other's fallback.
port=$((port + 1)); reset_root
start_server $port --no-passive
check "a server without passive mode: active instead" 'hello.txt 11' $U ls /127.0.0.1:$port
check "... also for a transfer"                        '^hello ftps$' $U cat /127.0.0.1:$port/hello.txt
stop_server
port=$((port + 1)); reset_root
start_server $port --no-active
check "a server without active mode: passive instead" 'hello.txt 11' $U --active ls /127.0.0.1:$port
check "... also for a transfer"                        '^hello ftps$' $U --active cat /127.0.0.1:$port/hello.txt
stop_server
port=$((port + 1)); reset_root
start_server $port --no-active --no-passive
check "a server with neither mode" 'FAILED.*unsupported' $U ls /127.0.0.1:$port
stop_server

# Active mode from behind a NAT router. The router (tests/portmap_test_gateway.py) is on this machine: its "external address" is 127.0.0.1
# and the port it maps one it listens on itself and passes on, so the server's connection to what PORT named really goes through it.
gateway_log=$work/gateway.log
start_gateway() {   # start_gateway ARGS... ; sets $NAT
  local pmp=$((port + 2000)) ssdp=$((port + 2001)) http=$((port + 2002))
  rm -f "$gateway_log"
  python3 tests/portmap_test_gateway.py $pmp $ssdp $http "$gateway_log" "$@" >"$work/gateway.out" 2>&1 &
  pids+=($!)
  for _ in $(seq 40); do grep -q READY "$gateway_log" 2>/dev/null && break; sleep 0.25; done
  NAT="--nat $pmp $ssdp --active"
}
logged() { grep -c "^$1" "$gateway_log" 2>/dev/null || true; }
mapped_run() {   # mapped_run NAME PROTOCOL GATEWAY-ARGS... : a listing, a read and a 3 MB file both ways, every data connection through the router
  local name=$1 protocol=$2; shift 2
  port=$((port + 1)); reset_root
  start_server $port
  start_gateway "$@"
  local S=/127.0.0.1:$port
  check "$name: list"            'hello.txt 11' $U $NAT ls $S
  check "$name: read"            '^hello ftps$' $U $NAT cat $S/hello.txt
  check "$name: put 3 MB"        'wrote 3000000 bytes' $U $NAT put $S/big.bin "$work/big.bin"
  "$tool" $U $NAT cat $S/big.bin > "$work/big.back" 2>/dev/null
  cmp -s "$work/big.bin" "$work/big.back" && cmp -s "$work/big.bin" "$root/big.bin" && ok "$name: 3 MB there and back, identical" || bad "$name: 3 MB there and back, identical"
  local maps unmaps forwards
  maps=$(logged "MAP $protocol"); unmaps=$(logged "UNMAP $protocol"); forwards=$(logged FORWARD)
  [ "$maps" -ge 4 ] && [ "$maps" = "$unmaps" ] && ok "$name: $maps mappings made and all removed" || bad "$name: mappings made and removed ($maps made, $unmaps removed)"
  [ "$forwards" -ge 4 ] && ok "$name: the server's connections came through the router ($forwards)" || bad "$name: the server's connections came through the router ($forwards)"
  [ "$(grep -c '^MAP' "$gateway_log")" = "$maps" ] && ok "$name: no other protocol was used" || bad "$name: no other protocol was used"
  stop_server   # (the gateway, started last)
  stop_server
}
echo "-- active mode through a NAT router's mapped port"
mapped_run "PCP" pcp
mapped_run "NAT-PMP (the router answers PCP with 'unsupported version')" natpmp --no-pcp
mapped_run "UPnP IGD 1" upnp --no-pcp --no-natpmp
mapped_run "UPnP IGD 2 (AddAnyPortMapping)" upnp --no-pcp --no-natpmp --igd2
mapped_run "PCP on a router that speaks all three" pcp --igd2
port=$((port + 1)); reset_root
start_server $port --plain
start_gateway
check "mapped port, plain FTP"   '^hello ftps$' $U --security plain $NAT cat /127.0.0.1:$port/hello.txt
[ "$(logged FORWARD)" = 1 ] && [ "$(logged UNMAP)" = 1 ] && ok "... through the router, mapping removed" || bad "... through the router, mapping removed"
stop_server
start_gateway --refuse
check "a router that refuses: passive instead" '^hello ftps$' $U --security plain $NAT cat /127.0.0.1:$port/hello.txt
[ "$(logged MAP)" = 0 ] && [ "$(logged FORWARD)" = 0 ] && ok "... and nothing was mapped" || bad "... and nothing was mapped"
stop_server
start_gateway --no-pcp --no-natpmp --no-upnp
began=$(date +%s%N)
check "a router that speaks no protocol: passive instead" '^hello ftps$' $U --security plain $NAT cat /127.0.0.1:$port/hello.txt
took=$(( ($(date +%s%N) - began) / 1000000 ))
[ "$took" -lt 4000 ] && ok "... found out in $took ms" || bad "... found out quickly ($took ms)"
stop_server
# The address and the ports set by hand (no router is asked: there is none).
check "fixed address, one port"  '^hello ftps$' $U --security plain --active --active-address 127.0.0.1 --active-ports $((port + 3000)) $((port + 3000)) cat /127.0.0.1:$port/hello.txt
grep -q "PORT 127,0,0,1,$(( (port + 3000) / 256 )),$(( (port + 3000) % 256 ))" "$work/server-$port.log" && ok "... the server was told that port" || bad "... the server was told that port"
check "a port range"             'hello.txt 11' $U --security plain --active --active-ports $((port + 3100)) $((port + 3109)) ls /127.0.0.1:$port
check "a fixed address that is not this machine's: refused by the server, passive instead" '^hello ftps$' $U --security plain --active --active-address 192.0.2.77 cat /127.0.0.1:$port/hello.txt
check "bad port range"           'bad --active-ports' $U --security plain --active --active-ports 5 4 ls /127.0.0.1:$port
stop_server

# Permissions with MFF, and on a server that has no command for them.
port=$((port + 1)); reset_root
start_server $port --mff
echo "-- permissions and times set with MFF"
check "chmod with MFF"          '^$' $U chmod /127.0.0.1:$port/hello.txt 600
[ "$(stat -c %a "$root/hello.txt")" = 600 ] && ok "MFF chmod on the server's disk" || bad "MFF chmod on the server's disk"
check "chmod with MFF, missing" 'FAILED.*not found' $U chmod /127.0.0.1:$port/missing 600
grep -q "MFF UNIX.mode=0600; /hello.txt" "$work/server-$port.log" && ok "it was MFF" || bad "it was MFF"
stop_server
port=$((port + 1)); reset_root
start_server $port --no-chmod
check "chmod on a server without it" 'FAILED.*unsupported' $U chmod /127.0.0.1:$port/hello.txt 600
[ "$(stat -c %a "$root/hello.txt")" != 600 ] && ok "nothing changed" || bad "nothing changed"
stop_server

# IPv6: the same server on ::1.
if python3 -c "import socket; s = socket.socket(socket.AF_INET6); s.bind(('::1', 0))" 2>/dev/null; then
  port=$((port + 1)); reset_root
  start_server $port --ipv6
  echo "-- IPv6 (::1), with TLS: passive (EPSV), then active (EPRT)"
  check "IPv6: certificate remembered for [::1]" 'hello.txt 11' $U --pin "$fingerprint" ls "/[::1]:$port"
  check "IPv6: wrong certificate" 'FAILED.*untrusted' $U --pin 0000000000000000000000000000000000000000000000000000000000000000 ls "/[::1]:$port"
  suite "[::1]:$port"
  extras "[::1]:$port" $port
  SEC="--active" suite "[::1]:$port"
  grep -q "EPSV" "$work/server-$port.log" && grep -q "EPRT |2|0:0:0:0:0:0:0:1|" "$work/server-$port.log" && ! grep -Eq "PASV|PORT [0-9]" "$work/server-$port.log" && ok "EPSV and EPRT only" || bad "EPSV and EPRT only"
  check "IPv6: no brackets, no server" 'FAILED' $U ls "/::1:$port"
  stop_server
  port=$((port + 1)); reset_root
  start_server $port --ipv6 --plain
  echo "-- IPv6 (::1), plain FTP"
  SEC="--security plain" suite "[::1]:$port"
  SEC="--security plain --active" extras "[::1]:$port" $port
  stop_server
else
  echo "SKIP IPv6: this host has no ::1 to listen on (the server side cannot be started; the client side is covered by FtpTest)"
fi

# Through a proxy: SOCKS5, SOCKS4a and HTTP CONNECT (tests/proxy_test_server.py), with and without a login at the proxy.
start_proxy() {   # start_proxy PORT ARGS...
  local pport=$1; shift
  python3 tests/proxy_test_server.py "$pport" "$@" >"$work/proxy-$pport.log" 2>&1 &
  pids+=($!)
  for _ in $(seq 40); do grep -q listening "$work/proxy-$pport.log" 2>/dev/null && break; sleep 0.25; done
}
through() {   # through NAME KIND PROXYPORT SERVER EXTRA...: reading, writing and listing through the proxy, and that it all went that way
  local name=$1 kind=$2 pport=$3 S=/$4; shift 4
  local P="--proxy $kind 127.0.0.1:$pport $*" before; before=$(grep -c CONNECT "$work/proxy-$pport.log")
  check "$name: list"       'hello.txt 11' $U $P ls $S
  check "$name: read"       '^hello ftps$' $U $P cat $S/hello.txt
  check "$name: put 3 MB"   'wrote 3000000 bytes' $U $P put $S/sub/big.bin "$work/big.bin"
  cmp -s "$work/big.bin" "$root/sub/big.bin" && ok "$name: 3 MB on the server's disk" || bad "$name: 3 MB on the server's disk"
  "$tool" $U $P cat $S/sub/big.bin > "$work/big.back" 2>/dev/null
  cmp -s "$work/big.bin" "$work/big.back" && ok "$name: get 3 MB, identical" || bad "$name: get 3 MB, identical"
  check "$name: two at once" '^pair 3000000 11$' $U $P --limit 2 pair $S/sub/big.bin $S/hello.txt
  check "$name: remove"     '^$' $U $P rm $S/sub/big.bin
  check "$name: active mode is not possible" 'FAILED.*unsupported' $U $P --active ls $S
  # Control and data: 6 commands with one control connection each (the pair has two), and a data connection for 6 of the transfers.
  local made=$(( $(grep -c CONNECT "$work/proxy-$pport.log") - before ))
  [ "$made" -ge 13 ] && ok "$name: every connection went through the proxy ($made)" || bad "$name: every connection went through the proxy ($made)"
}
port=$((port + 1)); reset_root
start_server $port
tls_server=127.0.0.1:$port
port=$((port + 1))
start_server $port --plain
plain_server=127.0.0.1:$port
pport=$((port + 1)); start_proxy $pport
aport=$((port + 2)); start_proxy $aport --user proxyuser --password proxysecret
port=$aport
echo "-- through a proxy"
through "SOCKS5, TLS"        socks5  $pport $tls_server
through "SOCKS5, plain"      socks5  $pport $plain_server --security plain
through "HTTP CONNECT, TLS"  http    $pport $tls_server
through "HTTP CONNECT, plain" http   $pport $plain_server --security plain
through "SOCKS4a, TLS"       socks4a $pport $tls_server
through "SOCKS5 with login"  socks5  $aport $tls_server --proxy-user proxyuser --proxy-password proxysecret
through "HTTP CONNECT with login" http $aport $tls_server --proxy-user proxyuser --proxy-password proxysecret
check "SOCKS5: a name through the proxy"   'hello.txt 11' $U --proxy socks5 127.0.0.1:$pport ls /localhost:${tls_server#*:}
grep -q "CONNECT localhost ${tls_server#*:}" "$work/proxy-$pport.log" && ok "the proxy resolved the name" || bad "the proxy resolved the name"
check "SOCKS5: login wanted, none given"   'FAILED.*(login required|unsupported)' $U --proxy socks5 127.0.0.1:$aport ls /$tls_server
check "SOCKS5: wrong proxy password"       'FAILED.*login failed' $U --proxy socks5 127.0.0.1:$aport --proxy-user proxyuser --proxy-password wrong ls /$tls_server
check "HTTP: login wanted, none given"     'FAILED.*login required' $U --proxy http 127.0.0.1:$aport ls /$tls_server
check "HTTP: wrong proxy password"         'FAILED.*login failed' $U --proxy http 127.0.0.1:$aport --proxy-user proxyuser --proxy-password wrong ls /$tls_server
check "no proxy there"                     'FAILED.*network error' $U --proxy socks5 127.0.0.1:1 ls /$tls_server
check "proxy cannot reach the server"      'FAILED.*(network error|not found)' $U --proxy socks5 127.0.0.1:$pport ls /127.0.0.1:1
if python3 -c "import socket; s = socket.socket(socket.AF_INET6); s.bind(('::1', 0))" 2>/dev/null; then
  port=$((port + 1))
  start_server $port --ipv6
  check "SOCKS5 to an IPv6 server"         '^hello ftps$' $U --proxy socks5 127.0.0.1:$pport cat "/[::1]:$port/hello.txt"
  check "HTTP CONNECT to an IPv6 server"   '^hello ftps$' $U --proxy http 127.0.0.1:$pport cat "/[::1]:$port/hello.txt"
  stop_server
else
  echo "SKIP a proxy to an IPv6 server: this host has no ::1 to listen on"
fi
cleanup; pids=()

# Implicit FTPS (port 990) needs a private network namespace to bind that port.
if unshare -rn true 2>/dev/null; then
  rm -f "$work/implicit.result"
  unshare -rn env TMPDIR="${TMPDIR:-/tmp}" "$0" --implicit-suite 2>&1
  if [ -f "$work/implicit.result" ]; then read -r p f < "$work/implicit.result"; pass=$((pass + p)); fail=$((fail + f)); else fail=$((fail + 1)); echo "FAIL implicit suite did not finish"; fi
fi
echo; echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
