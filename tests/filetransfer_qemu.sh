#!/usr/bin/env bash
# File Transfer's whole path in the real kernel under QEMU: a build with TCOS_FILETRANSFER_SELFTEST opens the File Transfer window once the
# network is up, connects to a paramiko SFTP server on this machine (tests/sftp_test_server.py, reached as 10.0.2.2 through QEMU's user network),
# accepts the server's identity the way a user does, uploads a 3 MiB file made in the guest and downloads hello.txt - with the window's own
# commands, its engine's worker thread, the kernel's TCP stack and SSH. Passes if the guest says so, the fingerprint the window showed is the
# server's, and the uploaded file arrived byte for byte.
# Uses its own build folder (build-filetransfer-qemu). Not part of run_host_tests.sh.
# Usage: tests/filetransfer_qemu.sh
set -uo pipefail
cd "$(dirname "$0")/.."
build=${BUILD:-build-filetransfer-qemu}
work=${TMPDIR:-/tmp}/tcos-filetransfer-qemu
venv=${TMPDIR:-/tmp}/tcos-sftp-live/venv   # (shared with tests/sftp_live.sh)
mkdir -p "$work" "$(dirname "$venv")"
if [ ! -x "$venv/bin/python" ] || ! "$venv/bin/python" -c "import paramiko" 2>/dev/null; then
  python3 -m venv "$venv" && "$venv/bin/pip" install --quiet paramiko pyftpdlib pyopenssl || { echo "cannot set up paramiko"; exit 1; }
fi
root=$work/root
rm -rf "$root"; mkdir -p "$root"
echo "hello sftp" > "$root/hello.txt"
port=$((24000 + RANDOM % 12000))
"$venv/bin/python" tests/sftp_test_server.py "$port" "$root" "$work/keys" >"$work/server.log" 2>&1 &
server=$!
trap 'kill $server 2>/dev/null; wait $server 2>/dev/null' EXIT
for _ in $(seq 40); do grep -q fingerprint "$work/server.log" 2>/dev/null && break; sleep 0.25; done
hex=$(awk '/fingerprint/ {print $2}' "$work/server.log")
[ -n "$hex" ] || { echo "the SFTP server did not start"; cat "$work/server.log"; exit 1; }
# The fingerprint as the window shows it: "SHA256:" and base64 without padding.
shown=$(python3 -c 'import base64,sys; print("SHA256:" + base64.b64encode(bytes.fromhex(sys.argv[1])).decode().rstrip("="))' "$hex")

cmake -S . -B "$build" -G Ninja "-DTCOS_FILETRANSFER_SELFTEST=sftp://alice:secret@10.0.2.2:$port/" >/dev/null || exit 1
cmake --build "$build" >/dev/null || { echo "the build failed"; exit 1; }
cmake --build "$build" --target vars >/dev/null
scripts/qemu-run.py --build-dir "$build" --timeout "${QEMU_SECONDS:-360}" --idle 0 --quiet || true   # (ends when the selftest does: hardware::QemuTestExit)
grep -a -E "filetransfer-selftest:|DHCP|Network.*address" "$build/debugcon.log" | head -30 || true

fail=0
grep -a -q "filetransfer-selftest: PASSED" "$build/debugcon.log" || { echo "FAIL the guest did not pass"; fail=1; }
grep -a -q -F "filetransfer-selftest: identity $shown" "$build/debugcon.log" || { echo "FAIL the window did not show the server's fingerprint ($shown)"; fail=1; }
grep -a -q "filetransfer-selftest: downloaded: hello sftp" "$build/debugcon.log" || { echo "FAIL hello.txt did not arrive in the guest"; fail=1; }
# The file the guest made, made again here.
python3 - "$work/expected.bin" <<'PY'
import sys
n = 3 * 1024 * 1024 + 123
open(sys.argv[1], "wb").write(bytes(((i * 31 + (i >> 8) + 7) & 0xFF) for i in range(n)))
PY
cmp -s "$work/expected.bin" "$root/transfer-selftest.bin" || { echo "FAIL the uploaded file is not what the guest made"; ls -l "$root"; fail=1; }
[ $fail -eq 0 ] && echo "filetransfer_qemu: PASSED" || echo "filetransfer_qemu: FAILED"
exit $fail
