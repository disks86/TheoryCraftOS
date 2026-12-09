#!/usr/bin/env bash
# Runs FtpFileSystem against a real FTPS server on loopback: pyftpdlib (installed from PyPI into a throwaway virtualenv, needs network access
# the first time) with TLS, user alice (read and write) and anonymous (read only). Covers explicit FTPS (AUTH TLS) and implicit FTPS (port 990,
# which needs a private network namespace: `unshare -rn`), certificates of both kinds and their being remembered, servers with and without MLSD,
# the login (good, wrong, anonymous, refused anonymous), listing, reading (also from the middle of a file), writing, appending, creating, renaming
# and deleting, a multi-megabyte file in both directions, modification times (listed, and set with MFMT), a certificate that waits to be
# confirmed, the security choice per server (explicit and implicit TLS forced, and plain FTP against a server without TLS: the whole list of
# checks again), and the failures. Not part of run_host_tests.sh.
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
    check "old date in a listing"   'hello.txt 11 mtime=999993600$' $U ls $S
    check "old date of a folder"    'sub/ 0 mtime=999993600$' $U ls $S
    check "old date in stat"        'hello.txt file 11 mtime=999993600' $U stat $S/hello.txt
    check "recent date in a listing" "inner.txt 7 mtime=$((recent - recent % 60))\$" $U ls $S/sub
    check "recent date in stat"     "inner.txt file 7 mtime=$((recent - recent % 60))" $U stat $S/sub/inner.txt
  else
    touch -d @$recent "$root/sub/inner.txt"
    check "time in a listing"       "inner.txt 7 mtime=$recent\$" $U ls $S/sub
    check "time in stat"            "inner.txt file 7 mtime=$recent" $U stat $S/sub/inner.txt
    check "set the time"            '^$' $U touch $S/hello.txt 1000000000
    check "set time in a listing"   'hello.txt 11 mtime=1000000000$' $U ls $S
    check "set time in stat"        'hello.txt file 11 mtime=1000000000' $U stat $S/hello.txt
    [ "$(stat -c %Y "$root/hello.txt")" = 1000000000 ] && { pass=$((pass + 1)); echo "ok   set time on the server's disk"; } || { fail=$((fail + 1)); echo "FAIL set time on the server's disk"; }
    touch -d @1234567890 "$root/sub"   # (pyftpdlib's MFMT takes files only)
    check "folder time in a listing" 'sub/ 0 mtime=1234567890$' $U ls $S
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
  src/FileSystem/FileSystemTypes.cpp src/Network/Ftp/*.cpp src/Network/ServerNetwork.cpp src/Network/NetworkStack.cpp src/Network/NetworkStackIpv6.cpp src/Network/EgressQueue.cpp src/Network/NetworkStackSet.cpp src/Network/Dhcp/*.cpp \
  src/Network/Dns/*.cpp src/Network/Ip/*.cpp src/Network/Link/*.cpp src/Network/Udp/*.cpp src/Network/Tcp/*.cpp src/Network/Checksum.cpp \
  src/Network/Tls/TlsSocket.cpp src/Network/Tls/TlsKeys.cpp src/Network/Tls/TlsCertificate.cpp src/Network/Tls/TlsSession.cpp src/Crypto/*.cpp -o "$tool" 2>&1 | grep -E "error" -A3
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

# Implicit FTPS (port 990) needs a private network namespace to bind that port.
if unshare -rn true 2>/dev/null; then
  rm -f "$work/implicit.result"
  unshare -rn env TMPDIR="${TMPDIR:-/tmp}" "$0" --implicit-suite 2>&1
  if [ -f "$work/implicit.result" ]; then read -r p f < "$work/implicit.result"; pass=$((pass + p)); fail=$((fail + f)); else fail=$((fail + 1)); echo "FAIL implicit suite did not finish"; fi
fi
echo; echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
