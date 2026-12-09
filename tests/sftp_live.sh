#!/usr/bin/env bash
# Runs SftpFileSystem against real SSH servers on loopback: a paramiko based SFTP server (tests/sftp_test_server.py, paramiko installed from PyPI
# into a throwaway virtualenv, needs network access the first time) with password login, once for each host key type and with different ciphers
# and MACs, and - for the SSH transport alone - the machine's OpenSSH sshd (which cannot check passwords without root, so the login is refused
# after the key exchange and the host key check have worked). Covers listing, reading, writing, creating, renaming and deleting, a multi-megabyte
# file in both directions, modification times (listed and set) and the read-only flag, the failures, the login, the host key being remembered
# and a host key that waits to be confirmed; logins with Ed25519, RSA (protected with a passphrase) and ECDSA keys made here (with ssh-keygen,
# or with Python's cryptography package where there is none), keyboard-interactive in two rounds, a key and then a password, the banner;
# Unix permissions read and set, the home folder, several files on several connections, and SOCKS5, SOCKS4a and HTTP CONNECT proxies
# (tests/proxy_test_server.py). Not part of run_host_tests.sh.
# Usage: tests/sftp_live.sh
set -uo pipefail
cd "$(dirname "$0")/.."
repo=$PWD
work=${TMPDIR:-/tmp}/tcos-sftp-live
mkdir -p "$work"
venv=$work/venv
if [ ! -x "$venv/bin/python" ] || ! "$venv/bin/python" -c "import paramiko" 2>/dev/null; then
  python3 -m venv "$venv" && "$venv/bin/pip" install --quiet paramiko pyftpdlib pyopenssl || { echo "cannot set up paramiko"; exit 1; }
fi
tool=$work/SftpLive
g++ -std=c++20 -O1 -g -fsanitize=address,undefined -I src -I tests -Wall -Wextra -Wno-unused-parameter tests/SftpLive.cpp tests/KernelStubs.cpp src/Kernel/Sync.cpp \
  src/FileSystem/FileSystemTypes.cpp src/Network/Sftp/*.cpp src/Network/Ssh/*.cpp src/Network/Proxy/*.cpp src/Network/ServerNetwork.cpp src/Network/NetworkStack.cpp src/Network/NetworkStackIpv6.cpp src/Network/EgressQueue.cpp src/Network/NetworkStackSet.cpp \
  src/Network/Dhcp/*.cpp src/Network/Dns/*.cpp src/Network/Ip/*.cpp src/Network/Link/*.cpp src/Network/Udp/*.cpp src/Network/Tcp/*.cpp src/Network/Checksum.cpp src/Crypto/*.cpp -o "$tool" 2>&1 | grep -E "error" -A3
[ -x "$tool" ] || exit 1

root=$work/root
rm -rf "$root"; mkdir -p "$root/sub"
echo "hello sftp" > "$root/hello.txt"
echo nested > "$root/sub/inner.txt"
head -c 3000000 /dev/urandom > "$work/big.bin"

pids=()
cleanup() { for p in "${pids[@]}"; do kill "$p" 2>/dev/null; wait "$p" 2>/dev/null; done; }
trap cleanup EXIT
pass=0; fail=0
# check NAME EXPECT-REGEX ARGS...
check() {
  local name=$1 expect=$2; shift 2
  local out; out=$(timeout 90 "$tool" "$@" 2>&1)
  if echo "$out" | grep -Eq "$expect"; then pass=$((pass + 1)); echo "ok   $name"; else fail=$((fail + 1)); echo "FAIL $name"; echo "$out" | sed 's/^/     /' | head -6; fi
}
start_server() {   # start_server PORT ARGS... ; sets $fingerprint
  local port=$1; shift
  "$venv/bin/python" tests/sftp_test_server.py "$port" "$root" "$work/keys" "$@" >"$work/server-$port.log" 2>&1 &
  pids+=($!)
  for _ in $(seq 40); do grep -q fingerprint "$work/server-$port.log" 2>/dev/null && break; sleep 0.25; done
  fingerprint=$(awk '/fingerprint/ {print $2}' "$work/server-$port.log")
}

port=$((24000 + RANDOM % 12000))
for key in ed25519 ecdsa rsa; do
  start_server $((port)) --key $key
  S=/127.0.0.1:$port
  U="--user alice --password secret"
  check "[$key] connect and list"   'hello.txt 11' $U ls $S
  check "[$key] pinned right key"   'hello.txt 11' $U --pin "$fingerprint" ls $S
  check "[$key] pinned wrong key"   'FAILED.*untrusted' $U --pin 0000000000000000000000000000000000000000000000000000000000000000 ls $S
  kill "${pids[-1]}"; wait "${pids[-1]}" 2>/dev/null; pids=("${pids[@]:0:${#pids[@]}-1}")
  port=$((port + 1))
done

start_server $port --key ed25519 --cipher aes256-ctr --mac hmac-sha2-512
check "aes256-ctr + hmac-sha2-512 (not etm)" 'hello.txt 11' --user alice --password secret ls /127.0.0.1:$port
kill "${pids[-1]}"; wait "${pids[-1]}" 2>/dev/null; pids=("${pids[@]:0:${#pids[@]}-1}")
port=$((port + 1))
start_server $port --key rsa --cipher aes128-ctr --mac hmac-sha2-256
check "aes128-ctr + hmac-sha2-256 (not etm)" 'hello.txt 11' --user alice --password secret ls /127.0.0.1:$port
kill "${pids[-1]}"; wait "${pids[-1]}" 2>/dev/null; pids=("${pids[@]:0:${#pids[@]}-1}")
port=$((port + 1))

start_server $port --key ed25519
S=/127.0.0.1:$port
U="--user alice --password secret"
check "no login yet"           'FAILED.*login required' ls $S
check "wrong password"         'FAILED.*login failed' --user alice --password wrong ls $S
check "unknown user"           'FAILED.*login failed' --user bob --password secret ls $S
check "list the root"          'sub/ 0' $U ls $S
check "list a folder"          'inner.txt 7' $U ls $S/sub
check "no such folder"         'FAILED.*not found' $U ls $S/nothing
check "stat file"              'hello.txt file 11' $U stat $S/hello.txt
check "stat folder"            'sub directory' $U stat $S/sub
check "stat missing"           'FAILED.*not found' $U stat $S/missing
check "read"                   'hello sftp' $U cat $S/hello.txt
check "read nested"            'nested' $U cat $S/sub/inner.txt
check "read a folder"          'FAILED.*(is a directory|invalid)' $U cat $S/sub
check "write new file"         'wrote 12 bytes' $U write $S/new.txt "first write."
check "read it back"           'first write\.' $U cat $S/new.txt
check "rewrite shorter"        'wrote 5 bytes' $U write $S/new.txt "again"
check "read rewritten"         '^again$' $U cat $S/new.txt
check "append"                 'wrote 5 bytes' $U append $S/new.txt "-more"
check "read appended"          'again-more' $U cat $S/new.txt
check "truncate"               '^$' $U truncate $S/new.txt 3
check "read truncated"         '^aga$' $U cat $S/new.txt
check "mkdir"                  '^$' $U mkdir $S/made
check "mkdir again"            'FAILED.*already exists' $U mkdir $S/made
check "put 3 MB"               'wrote 3000000 bytes' $U put $S/made/big.bin "$work/big.bin"
check "stat big"               'big.bin file 3000000' $U stat $S/made/big.bin
"$tool" $U cat $S/made/big.bin > "$work/big.back" 2>/dev/null
if cmp -s "$work/big.bin" "$work/big.back"; then pass=$((pass + 1)); echo "ok   get 3 MB, identical"; else fail=$((fail + 1)); echo "FAIL get 3 MB, identical"; fi
cmp -s "$work/big.bin" "$root/made/big.bin" && { pass=$((pass + 1)); echo "ok   3 MB on the server's disk"; } || { fail=$((fail + 1)); echo "FAIL 3 MB on the server's disk"; }
check "rename"                 '^$' $U mv $S/made/big.bin $S/made/moved.bin
check "listing after rename"   'moved.bin 3000000' $U ls $S/made
check "rename onto existing"   'FAILED.*already exists' $U mv $S/new.txt $S/hello.txt
check "remove non-empty folder" 'FAILED.*not empty' $U rm $S/made
check "remove file"            '^$' $U rm $S/made/moved.bin
check "remove folder"          '^$' $U rm $S/made
check "gone"                   'FAILED.*not found' $U stat $S/made
check "remove missing"         'FAILED.*not found' $U rm $S/made
check "unicode name"           'wrote 3 bytes' $U write "$S/café €.txt" abc
check "unicode listing"        'café €.txt 3' $U ls $S
# Modification times, and the read-only flag (the write bits of the permissions).
recent=$(( $(date +%s) - 7200 ))
touch -d @$recent "$root/sub/inner.txt"; touch -d @1000000000 "$root/sub"
check "time in a listing"       "inner.txt 7 mtime=$recent\$" $U ls $S/sub
check "time in stat"            "inner.txt file 7 mtime=$recent" $U stat $S/sub/inner.txt
check "time of a folder"        'sub/ 0 mtime=1000000000$' $U ls $S
check "set the time"            '^$' $U touch $S/hello.txt 1000000000
check "set time in a listing"   'hello.txt 11 mtime=1000000000$' $U ls $S
check "set time in stat"        'hello.txt file 11 mtime=1000000000$' $U stat $S/hello.txt
[ "$(stat -c %Y "$root/hello.txt")" = 1000000000 ] && { pass=$((pass + 1)); echo "ok   set time on the server's disk"; } || { fail=$((fail + 1)); echo "FAIL set time on the server's disk"; }
check "set the time of a folder" '^$' $U touch $S/sub 1234567890
check "folder time in stat"     'sub directory 0 mtime=1234567890' $U stat $S/sub
check "set time, missing file"  'FAILED.*not found' $U touch $S/missing 1000000000
check "a time past 2106"        'FAILED.*invalid argument' $U touch $S/hello.txt 4294967296
check "make read-only"          '^$' $U readonly $S/hello.txt 1
check "read-only in stat"       'hello.txt file 11 mtime=1000000000 read-only' $U stat $S/hello.txt
[ "$(stat -c %a "$root/hello.txt")" = 444 ] && { pass=$((pass + 1)); echo "ok   read-only on the server's disk"; } || { fail=$((fail + 1)); echo "FAIL read-only on the server's disk"; }
check "make writable"           '^$' $U readonly $S/hello.txt 0
check "writable in stat"        'hello.txt file 11 mtime=1000000000$' $U stat $S/hello.txt
[ "$(stat -c %a "$root/hello.txt")" = 644 ] && { pass=$((pass + 1)); echo "ok   writable on the server's disk"; } || { fail=$((fail + 1)); echo "FAIL writable on the server's disk"; }
check "read-only, missing file" 'FAILED.*not found' $U readonly $S/missing 1
check "time of creation: none in SFTP" 'FAILED.*unsupported' $U created $S/hello.txt 1000000000
# A host key that has to be confirmed first: refused until it is, and what was offered is there to show.
check "ask first: not trusted yet"  'FAILED.*untrusted' $U --ask ls $S
check "ask first: what was offered" "^pending $fingerprint changed=0\$" $U --confirm ls $S
check "ask first: confirmed, works" 'hello.txt 11' $U --confirm ls $S
check "changed key: what was offered" "^pending $fingerprint changed=1\$" $U --pin 0000000000000000000000000000000000000000000000000000000000000000 --confirm ls $S
check "changed key: confirmed, works" '^hello sftp$' $U --pin 0000000000000000000000000000000000000000000000000000000000000000 --confirm cat $S/hello.txt
check "known key: nothing to confirm" '^hello sftp$' $U --pin "$fingerprint" --confirm cat $S/hello.txt
check "unreachable server"     'FAILED.*network error' $U ls /127.0.0.1:1
check "host name (localhost)"  'hello.txt 11' $U ls /localhost:$port
kill "${pids[-1]}"; wait "${pids[-1]}" 2>/dev/null; pids=("${pids[@]:0:${#pids[@]}-1}")
port=$((port + 1))
ok() { pass=$((pass + 1)); echo "ok   $1"; }
bad() { fail=$((fail + 1)); echo "FAIL $1"; }

# Keys to log in with: Ed25519 and ECDSA (the latter in the PEM form) without a passphrase, RSA with one, and one the server does not know.
keys=$work/userkeys
rm -rf "$keys"; mkdir -p "$keys"
if command -v ssh-keygen >/dev/null; then
  echo "-- user keys made with ssh-keygen"
  ssh-keygen -q -t ed25519 -N "" -C "alice@test" -f "$keys/id_ed25519" && ssh-keygen -q -t rsa -b 3072 -N "key passphrase" -f "$keys/id_rsa" &&
    ssh-keygen -q -t ecdsa -b 384 -m PEM -N "" -f "$keys/id_ecdsa" && ssh-keygen -q -t ed25519 -N "" -f "$keys/id_unknown" || { echo "cannot make keys"; exit 1; }
else
  echo "-- user keys made with Python's cryptography package (no ssh-keygen on this machine)"
  "$venv/bin/python" - "$keys" <<'PY' || { echo "cannot make keys"; exit 1; }
import sys
from cryptography.hazmat.primitives import serialization as ser
from cryptography.hazmat.primitives.asymmetric import ed25519, rsa, ec
def write(name, key, fmt, enc):
    open(sys.argv[1] + "/" + name, "wb").write(key.private_bytes(ser.Encoding.PEM, fmt, enc))
    open(sys.argv[1] + "/" + name + ".pub", "wb").write(key.public_key().public_bytes(ser.Encoding.OpenSSH, ser.PublicFormat.OpenSSH) + b" alice@test\n")
write("id_ed25519", ed25519.Ed25519PrivateKey.generate(), ser.PrivateFormat.OpenSSH, ser.NoEncryption())
write("id_rsa", rsa.generate_private_key(65537, 3072), ser.PrivateFormat.OpenSSH, ser.BestAvailableEncryption(b"key passphrase"))
write("id_ecdsa", ec.generate_private_key(ec.SECP384R1()), ser.PrivateFormat.TraditionalOpenSSL, ser.NoEncryption())
write("id_unknown", ed25519.Ed25519PrivateKey.generate(), ser.PrivateFormat.OpenSSH, ser.NoEncryption())
PY
fi

echo "-- logins with keys and with questions"
start_server $port --key ed25519 --authorized "$keys/id_ed25519.pub" --authorized "$keys/id_rsa.pub" --authorized "$keys/id_ecdsa.pub" --interactive --banner "Authorized use only" --home sub
S=/127.0.0.1:$port
log=$work/server-$port.log
check "Ed25519 key"                    'hello.txt 11' --user alice --identity "$keys/id_ed25519" ls $S
grep -q "^publickey ssh-ed25519" "$log" && ok "the server took the Ed25519 key" || bad "the server took the Ed25519 key"
check "RSA key with its passphrase"    'hello.txt 11' --user alice --identity "$keys/id_rsa" --passphrase "key passphrase" ls $S
grep -q "^publickey ssh-rsa" "$log" && ok "the server took the RSA key" || bad "the server took the RSA key"
check "RSA key without the passphrase" 'FAILED key file: login required \(protected' --user alice --identity "$keys/id_rsa" ls $S
check "RSA key, wrong passphrase"      'FAILED key file: login failed' --user alice --identity "$keys/id_rsa" --passphrase "not it" ls $S
check "ECDSA key (PEM file)"           'hello.txt 11' --user alice --identity "$keys/id_ecdsa" ls $S
grep -q "^publickey ecdsa-sha2-nistp384" "$log" && ok "the server took the ECDSA key" || bad "the server took the ECDSA key"
check "a public key file is no key"    'FAILED key file: corrupt' --user alice --identity "$keys/id_ed25519.pub" ls $S
check "a key the server does not know" 'FAILED.*login failed \(login: refused\)' --user alice --identity "$keys/id_unknown" ls $S
check "unknown key, then the password" 'hello.txt 11' --user alice --password secret --identity "$keys/id_unknown" ls $S
check "a key for another user"         'FAILED.*login failed' --user bob --identity "$keys/id_ed25519" ls $S
before=$(grep -c "^interactive" "$log")
check "questions: both rounds answered" 'hello.txt 11' --user alice --answer secret --answer 424242 ls $S
check "questions: the first is hidden"  '^prompt Login\|Answer to get in\|Password: :0$' --user alice --answer secret --answer 424242 ls $S
check "questions: the second is shown"  '^prompt Second step\|\|Code: :1$' --user alice --answer secret --answer 424242 ls $S
[ $(( $(grep -c "^interactive" "$log") - before )) -eq 3 ] && ok "the server went through its questions" || bad "the server went through its questions"
check "the banner"                      '^banner Authorized use only$' --user alice --answer secret --answer 424242 ls $S
check "questions: a wrong code"         'FAILED.*login failed' --user alice --answer secret --answer 1 ls $S
check "questions: given up"             'FAILED.*login required \(login: cancelled\)' --user alice --give-up ls $S
check "the password answers one hidden question, the next needs somebody" 'FAILED.*login failed' --user alice --password wrong ls $S
check "the folder the login starts in"  '^home /sub$' --user alice --password secret home $S
kill "${pids[-1]}"; wait "${pids[-1]}" 2>/dev/null; pids=("${pids[@]:0:${#pids[@]}-1}")
port=$((port + 1))

start_server $port --key ed25519 --authorized "$keys/id_ed25519.pub" --then-password
S=/127.0.0.1:$port
check "a key and then the password"     'hello.txt 11' --user alice --password secret --identity "$keys/id_ed25519" ls $S
check "the key alone is not enough"     'FAILED.*login required \(login: nothing to offer\)' --user alice --identity "$keys/id_ed25519" ls $S
check "the password alone is not enough" 'FAILED.*login required \(login: nothing to offer\)' --user alice --password secret ls $S
check "the key, then a wrong password"  'FAILED.*login failed \(login: refused\)' --user alice --password wrong --identity "$keys/id_ed25519" ls $S
kill "${pids[-1]}"; wait "${pids[-1]}" 2>/dev/null; pids=("${pids[@]:0:${#pids[@]}-1}")
port=$((port + 1))

# Key files in the other forms: the old encrypted PEM, encrypted PKCS #8 (PBKDF2, scrypt, the PKCS #12 scheme), OpenSSH's with 3des-cbc and
# PuTTY's .ppk (written by tests/gen_ssh_key_vectors.py's writer, after PuTTY's manual: there is no puttygen on most machines); and
# certificates, made by the cryptography package and checked by it again in the server.
echo "-- key files of other kinds, and certificates"
formats=$work/keyformats
rm -rf "$formats"; mkdir -p "$formats"
"$venv/bin/python" - "$formats" tests/gen_ssh_key_vectors.py <<'PY' || { echo "cannot make the key files"; exit 1; }
import sys, time
out = sys.argv[1]
exec(open(sys.argv[2]).read().split("# ==== the vectors")[0])     # the writers: ppk(), reencrypt(), openssl(), pem()
from cryptography.hazmat.primitives.serialization import SSHCertificateBuilder, SSHCertificateType
def public_line(key): return key.public_key().public_bytes(ser.Encoding.OpenSSH, ser.PublicFormat.OpenSSH) + b" alice@test\n"
def write(name, data, key):
    open(out + "/" + name, "wb").write(data)
    open(out + "/" + name + ".pub", "wb").write(public_line(key))
P8, T = ser.PrivateFormat.PKCS8, ser.PrivateFormat.TraditionalOpenSSL
ed, ed2, r, p256, p384 = (ed25519.Ed25519PrivateKey.generate(), ed25519.Ed25519PrivateKey.generate(), rsa.generate_private_key(65537, 2048),
                          ec.generate_private_key(ec.SECP256R1()), ec.generate_private_key(ec.SECP384R1()))
write("legacy_rsa_des3", openssl(["rsa", "-traditional", "-des3", "-passout", "pass:key passphrase"], pem(r, T)), r)
write("legacy_ec_aes256", openssl(["ec", "-aes256", "-passout", "pass:key passphrase"], pem(p256, T)), p256)
write("pkcs8_ed25519_pbkdf2", pem(ed, P8, b"key passphrase"), ed)
write("pkcs8_ec_scrypt", openssl(["pkcs8", "-topk8", "-scrypt", "-passout", "pass:key passphrase"], pem(p384, P8)), p384)
write("pkcs8_rsa_pbe_3des", openssl(["pkcs8", "-topk8", "-v1", "PBE-SHA1-3DES", "-passout", "pass:key passphrase"], pem(r, P8)), r)
write("openssh_ed25519_3des", reencrypt(openssh(ed2), "3des-cbc", b"key passphrase", rounds=16), ed2)
write("putty3_ed25519.ppk", ppk(ed, 3, b"key passphrase", memory=8192, passes=8, lanes=1), ed)
write("putty3_rsa.ppk", ppk(r, 3, b"key passphrase", flavour="Argon2i", memory=1024, passes=3, lanes=2), r)
write("putty3_ec_plain.ppk", ppk(p256, 3), p256)
write("putty2_ec.ppk", ppk(p384, 2, b"key passphrase"), p384)
# Certificates: an authority the server trusts and one it does not.
ca, stranger = ec.generate_private_key(ec.SECP256R1()), ed25519.Ed25519PrivateKey.generate()
open(out + "/ca.pub", "wb").write(public_line(ca))
user_ed, user_rsa, user_ec = ed25519.Ed25519PrivateKey.generate(), rsa.generate_private_key(65537, 2048), ec.generate_private_key(ec.SECP521R1())
now = int(time.time())
def certify(name, key, by=ca, principals=(b"alice",), after=now - 3600, before=now + 3600):
    cert = (SSHCertificateBuilder().public_key(key.public_key()).serial(1).type(SSHCertificateType.USER).key_id(name.encode()).valid_principals(list(principals))
            .valid_after(after).valid_before(before).add_extension(b"permit-pty", b"").sign(by))
    open(out + "/" + name + "-cert.pub", "wb").write(cert.public_bytes() + b"\n")
for name, key in (("user_ed25519", user_ed), ("user_rsa", user_rsa), ("user_ecdsa", user_ec)):
    open(out + "/" + name, "wb").write(openssh(key))
    certify(name, key)
certify("expired", user_ed, after=now - 7200, before=now - 3600)
certify("for_bob", user_ed, principals=(b"bob",))
certify("untrusted", user_ed, by=stranger)
PY
authorized=()
for f in "$formats"/*.pub; do case "$f" in *-cert.pub|*/ca.pub) ;; *) authorized+=(--authorized "$f") ;; esac; done
start_server $port --key ed25519 "${authorized[@]}" --cert-authority "$formats/ca.pub"
S=/127.0.0.1:$port
log=$work/server-$port.log
P="--passphrase"
for f in legacy_rsa_des3 legacy_ec_aes256 pkcs8_ed25519_pbkdf2 pkcs8_ec_scrypt pkcs8_rsa_pbe_3des openssh_ed25519_3des putty3_ed25519.ppk putty3_rsa.ppk putty2_ec.ppk; do
  before=$(grep -c "^publickey" "$log")
  check "key file $f"                   'hello.txt 11' --user alice --identity "$formats/$f" $P "key passphrase" ls $S
  [ $(( $(grep -c "^publickey" "$log") - before )) -ge 1 ] && ok "the server took the key of $f" || bad "the server took the key of $f"
  check "key file $f, no passphrase"    'FAILED key file: login required \(protected' --user alice --identity "$formats/$f" ls $S
  check "key file $f, wrong passphrase" 'FAILED key file: login failed' --user alice --identity "$formats/$f" $P "not it" ls $S
done
check "key file putty3_ec_plain.ppk"    'hello.txt 11' --user alice --identity "$formats/putty3_ec_plain.ppk" ls $S
for k in user_ed25519 user_rsa user_ecdsa; do
  before=$(grep -c "^certificate " "$log")
  check "certificate of $k"             'hello.txt 11' --user alice --identity "$formats/$k" --certificate "$formats/$k-cert.pub" ls $S
  [ $(( $(grep -c "^certificate " "$log") - before )) -ge 1 ] && ok "the server checked the certificate of $k" || bad "the server checked the certificate of $k"
  check "$k without its certificate"    'FAILED.*login failed \(login: refused\)' --user alice --identity "$formats/$k" ls $S
done
check "a certificate that has run out"  'FAILED.*login failed \(login: refused\)' --user alice --identity "$formats/user_ed25519" --certificate "$formats/expired-cert.pub" ls $S
grep -q "^certificate refused: not valid now" "$log" && ok "the server said why (run out)" || bad "the server said why (run out)"
check "a certificate for another user"  'FAILED.*login failed \(login: refused\)' --user alice --identity "$formats/user_ed25519" --certificate "$formats/for_bob-cert.pub" ls $S
grep -q "^certificate refused: not for this user" "$log" && ok "the server said why (another user)" || bad "the server said why (another user)"
check "an authority the server does not trust" 'FAILED.*login failed \(login: refused\)' --user alice --identity "$formats/user_ed25519" --certificate "$formats/untrusted-cert.pub" ls $S
grep -q "^certificate refused: its authority is not trusted" "$log" && ok "the server said why (authority)" || bad "the server said why (authority)"
check "refused certificate, then the password" 'hello.txt 11' --user alice --password secret --identity "$formats/user_ed25519" --certificate "$formats/expired-cert.pub" ls $S
check "another key's certificate"       'FAILED certificate: invalid argument' --user alice --identity "$formats/user_rsa" --certificate "$formats/user_ed25519-cert.pub" ls $S
check "a public key is no certificate"  'FAILED certificate: corrupt' --user alice --identity "$formats/user_ed25519" --certificate "$formats/ca.pub" ls $S
kill "${pids[-1]}"; wait "${pids[-1]}" 2>/dev/null; pids=("${pids[@]:0:${#pids[@]}-1}")
port=$((port + 1))

echo "-- permissions, the home folder, several connections"
start_server $port --key ed25519
S=/127.0.0.1:$port
chmod 644 "$root/hello.txt"; chmod 755 "$root/sub"
check "mode of a file"           '^mode 644$' $U mode $S/hello.txt
check "mode of a folder"         '^mode 755$' $U mode $S/sub
check "chmod"                    '^$' $U chmod $S/hello.txt 640
[ "$(stat -c %a "$root/hello.txt")" = 640 ] && ok "chmod on the server's disk" || bad "chmod on the server's disk"
check "mode after chmod"         '^mode 640$' $U mode $S/hello.txt
check "chmod of a folder"        '^$' $U chmod $S/sub 2750
[ "$(stat -c %a "$root/sub")" = 2750 ] && ok "folder mode on the server's disk" || bad "folder mode on the server's disk"
check "mode and time at once"    '^$' $U chmodtouch $S/hello.txt 604 1111111111
[ "$(stat -c '%a %Y' "$root/hello.txt")" = "604 1111111111" ] && ok "mode and time on the server's disk" || bad "mode and time on the server's disk"
check "chmod, missing file"      'FAILED.*not found' $U chmod $S/missing 600
chmod 644 "$root/hello.txt"; chmod 755 "$root/sub"
check "home folder"              '^home /$' $U home $S
cp "$work/big.bin" "$root/big.bin"
check "three files at once, one connection"    '^together 11 7 3000000 connections 1$' $U together $S/hello.txt $S/sub/inner.txt $S/big.bin
check "three files at once, three connections" '^together 11 7 3000000 connections 3$' $U --limit 3 together $S/hello.txt $S/sub/inner.txt $S/big.bin
check "three files at once, two connections"   '^together 11 7 3000000 connections 2$' $U --limit 2 together $S/hello.txt $S/sub/inner.txt $S/big.bin

echo "-- through a proxy"
start_proxy() {   # start_proxy PORT ARGS...
  local pport=$1; shift
  python3 tests/proxy_test_server.py "$pport" "$@" >"$work/proxy-$pport.log" 2>&1 &
  pids+=($!)
  for _ in $(seq 40); do grep -q listening "$work/proxy-$pport.log" 2>/dev/null && break; sleep 0.25; done
}
pport=$((port + 1)); start_proxy $pport
aport=$((port + 2)); start_proxy $aport --user proxyuser --password proxysecret
for kind in socks5 socks4a http; do
  before=$(grep -c CONNECT "$work/proxy-$pport.log")
  check "$kind: list"        'hello.txt 11' $U --proxy $kind 127.0.0.1:$pport ls $S
  check "$kind: put 3 MB"    'wrote 3000000 bytes' $U --proxy $kind 127.0.0.1:$pport put $S/sub/big.bin "$work/big.bin"
  cmp -s "$work/big.bin" "$root/sub/big.bin" && ok "$kind: 3 MB on the server's disk" || bad "$kind: 3 MB on the server's disk"
  "$tool" $U --proxy $kind 127.0.0.1:$pport cat $S/sub/big.bin > "$work/big.back" 2>/dev/null
  cmp -s "$work/big.bin" "$work/big.back" && ok "$kind: get 3 MB, identical" || bad "$kind: get 3 MB, identical"
  check "$kind: two connections" '^together 11 3000000 connections 2$' $U --proxy $kind 127.0.0.1:$pport --limit 2 together $S/hello.txt $S/sub/big.bin
  check "$kind: remove"      '^$' $U --proxy $kind 127.0.0.1:$pport rm $S/sub/big.bin
  made=$(( $(grep -c "CONNECT 127.0.0.1 $port" "$work/proxy-$pport.log") - before ))
  [ "$made" -eq 6 ] && ok "$kind: every connection went through the proxy ($made)" || bad "$kind: every connection went through the proxy ($made)"
  check "$kind: a key where only a password is taken" 'FAILED.*login required \(login: nothing to offer\)' --user alice --identity "$keys/id_unknown" --proxy $kind 127.0.0.1:$pport ls $S
done
check "SOCKS5 with a login at the proxy" 'hello.txt 11' $U --proxy socks5 127.0.0.1:$aport --proxy-user proxyuser --proxy-password proxysecret ls $S
check "HTTP CONNECT with a login at the proxy" 'hello.txt 11' $U --proxy http 127.0.0.1:$aport --proxy-user proxyuser --proxy-password proxysecret ls $S
check "SOCKS5: a name through the proxy" 'hello.txt 11' $U --proxy socks5 127.0.0.1:$pport ls /localhost:$port
grep -q "CONNECT localhost $port" "$work/proxy-$pport.log" && ok "the proxy resolved the name" || bad "the proxy resolved the name"
check "SOCKS5: login wanted, none given" 'FAILED.*(login required|unsupported)' $U --proxy socks5 127.0.0.1:$aport ls $S
check "SOCKS5: wrong proxy password"     'FAILED.*login failed' $U --proxy socks5 127.0.0.1:$aport --proxy-user proxyuser --proxy-password wrong ls $S
check "HTTP: login wanted, none given"   'FAILED.*login required' $U --proxy http 127.0.0.1:$aport ls $S
check "HTTP: wrong proxy password"       'FAILED.*login failed' $U --proxy http 127.0.0.1:$aport --proxy-user proxyuser --proxy-password wrong ls $S
check "a proxy that is not there"        'FAILED.*network error' $U --proxy socks5 127.0.0.1:1 ls $S
check "a server the proxy cannot reach"  'FAILED.*(network error|not found)' $U --proxy socks5 127.0.0.1:$pport ls /127.0.0.1:1
port=$((port + 3))

# The SSH agent (src/Network/Ssh/SshAgent.hpp): logins with the keys it holds, and its protocol against other implementations of it.
echo "-- the SSH agent"
start_server $port --key ed25519 --authorized "$keys/id_ecdsa.pub" --authorized "$keys/id_rsa.pub"
S=/127.0.0.1:$port
check "agent: one key"                         'hello.txt 11' --user alice --agent-key "$keys/id_ecdsa" ls $S
check "agent: an RSA key"                      'hello.txt 11' --user alice --passphrase "key passphrase" --agent-key "$keys/id_rsa" ls $S
check "agent: the third key is the one"        'hello.txt 11' --user alice --agent-key "$keys/id_unknown" --agent-key "$keys/id_ed25519" --agent-key "$keys/id_ecdsa" ls $S
check "agent: no key the server knows"         'FAILED.*login failed \(login: refused\)' --user alice --agent-key "$keys/id_unknown" --agent-key "$keys/id_ed25519" ls $S
check "agent: ... then the password"           'hello.txt 11' --user alice --password secret --agent-key "$keys/id_unknown" --agent-key "$keys/id_ed25519" ls $S
check "agent: locked"                          'FAILED.*login required \(login: nothing to offer\)' --user alice --agent-key "$keys/id_ecdsa" --agent-locked ls $S
check "agent: locked, then the password"       'hello.txt 11' --user alice --password secret --agent-key "$keys/id_ecdsa" --agent-locked ls $S
check "agent: a key that asks is asked"        '^confirm SHA256:[A-Za-z0-9+/]{43} ' --user alice --agent-key "$keys/id_ecdsa" --agent-confirm yes ls $S
check "agent: a key that asks, allowed"        'hello.txt 11' --user alice --agent-key "$keys/id_ecdsa" --agent-confirm yes ls $S
check "agent: a key that asks, refused"        'FAILED.*login required \(login: nothing to offer\)' --user alice --agent-key "$keys/id_ecdsa" --agent-confirm no ls $S
check "agent: an identity first, then the agent" 'hello.txt 11' --user alice --identity "$keys/id_unknown" --agent-key "$keys/id_ecdsa" ls $S
check "agent: the identity is enough"          'hello.txt 11' --user alice --identity "$keys/id_ecdsa" --agent-key "$keys/id_unknown" ls $S
kill "${pids[-1]}"; wait "${pids[-1]}" 2>/dev/null; pids=("${pids[@]:0:${#pids[@]}-1}")
port=$((port + 1))
# The agent on a Unix socket (SftpLive agent-serve: the bridge), used by programs that are not ours.
agent_sock=$work/agent.sock
"$tool" --passphrase "key passphrase" --agent-key "$keys/id_ed25519" --agent-key "$keys/id_ecdsa" --agent-key "$keys/id_rsa" agent-serve "$agent_sock" >"$work/agent.log" 2>&1 &
pids+=($!)
for _ in $(seq 80); do grep -q "agent listening" "$work/agent.log" 2>/dev/null && break; sleep 0.25; done
if grep -q "agent listening" "$work/agent.log" 2>/dev/null; then
  interop=$(SSH_AUTH_SOCK=$agent_sock timeout 120 "$venv/bin/python" tests/ssh_agent_interop.py 3 2>&1)
  echo "$interop" | grep -E '^(ok|FAIL|SKIP) ' || echo "$interop" | sed 's/^/     /' | tail -8
  pass=$((pass + $(echo "$interop" | grep -c '^ok ')))
  fail=$((fail + $(echo "$interop" | grep -c '^FAIL ')))
  echo "$interop" | grep -q '^agent interop: [0-9]* passed, 0 failed$' || bad "agent interop: paramiko and hand-made messages against our agent (the script did not finish)"
  if command -v ssh-add >/dev/null; then   # OpenSSH's own client of the agent
    export SSH_AUTH_SOCK=$agent_sock
    [ "$(ssh-add -l 2>/dev/null | wc -l)" = 3 ] && ok "ssh-add -l lists the three keys" || bad "ssh-add -l lists the three keys"
    ssh-add -q "$keys/id_unknown" 2>/dev/null && [ "$(ssh-add -l 2>/dev/null | wc -l)" = 4 ] && ok "ssh-add adds a key" || bad "ssh-add adds a key"
    ssh-add -q -t 3600 "$keys/id_unknown" 2>/dev/null && ok "ssh-add -t adds it with a lifetime" || bad "ssh-add -t adds it with a lifetime"
    ssh-add -q -d "$keys/id_unknown" 2>/dev/null && [ "$(ssh-add -l 2>/dev/null | wc -l)" = 3 ] && ok "ssh-add -d removes it" || bad "ssh-add -d removes it"
    ssh-add -L 2>/dev/null | grep -qF "$(cut -d' ' -f2 "$keys/id_ed25519.pub")" && ok "ssh-add -L shows the public keys" || bad "ssh-add -L shows the public keys"
    ssh-add -q -D 2>/dev/null && ! ssh-add -l >/dev/null 2>&1 && ok "ssh-add -D removes all" || bad "ssh-add -D removes all"
    unset SSH_AUTH_SOCK
  else
    echo "SKIP agent: no ssh-add on this machine (OpenSSH's client is not tried against our agent; paramiko's and hand-made messages are)"
  fi
else
  bad "the agent's socket bridge started"
fi
# (Our logins against a real ssh-agent are not tried: the kernel's logins call its own SshAgent directly and there is no client of the
# agent protocol in the system to point at another agent.)
kill "${pids[-1]}" 2>/dev/null; wait "${pids[-1]}" 2>/dev/null; pids=("${pids[@]:0:${#pids[@]}-1}")

# The SSH transport against OpenSSH itself: the key exchange, the host key check and the encryption must work for it to get as far as refusing
# the password.
if [ -x /usr/bin/sshd ] && command -v ssh-keygen >/dev/null; then
  mkdir -p "$work/sshd"
  for key in ed25519 rsa ecdsa; do
    [ -f "$work/sshd/$key" ] || ssh-keygen -q -t $key -N "" -f "$work/sshd/$key"
    sport=$((port + 10))
    cat > "$work/sshd/$key.conf" <<CONF
Port $sport
ListenAddress 127.0.0.1
HostKey $work/sshd/$key
PidFile $work/sshd/pid
PasswordAuthentication yes
UsePAM no
LogLevel DEBUG
CONF
    /usr/bin/sshd -D -e -f "$work/sshd/$key.conf" >"$work/sshd/$key.log" 2>&1 &
    spid=$!
    sleep 1
    check "OpenSSH $key host key: kex, signature, encryption" 'FAILED.*login failed' $U ls /127.0.0.1:$sport
    kill $spid 2>/dev/null; wait $spid 2>/dev/null
    port=$((port + 1))
  done
else
  echo "SKIP OpenSSH: no sshd or ssh-keygen on this machine (the transport is only checked against paramiko)"
fi
echo; echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
