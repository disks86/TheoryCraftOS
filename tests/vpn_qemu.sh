#!/usr/bin/env bash
# The VPN's whole path in the real kernel under QEMU: a build with TCOS_VPN_SELFTEST imports a WireGuard configuration through VPN Connections
# (Import..., OK, a new master password for its private key), connects to tests/WireGuardTestServer on this machine (reached as 10.0.2.2
# through QEMU's user network), sends a UDP echo through the tunnel to the server's side (10.66.0.1:7) with the padlock closed, and
# disconnects with the padlock open again - through the window's own commands, the VPN's thread and the kernel's network.
# The server is built from the host tests (run_host_tests.sh WireGuardTestServer) and listens on a random UDP port.
# Uses its own build folder (build-vpn-qemu). Not part of run_host_tests.sh.
set -uo pipefail
cd "$(dirname "$0")/.."
build=${BUILD:-build-vpn-qemu}
work=${TMPDIR:-/tmp}/tcos-vpn-qemu
mkdir -p "$work"
tests/run_host_tests.sh WireGuardTestServer >"$work/server-build.log" 2>&1 || { echo "the test server did not build"; tail -20 "$work/server-build.log"; exit 1; }
server_bin=${TMPDIR:-/tmp}/tcos-host-tests/WireGuardTestServer
port=$((24000 + RANDOM % 12000))
"$server_bin" --port "$port" --verbose >"$work/server.log" 2>&1 &
server=$!
trap 'kill $server 2>/dev/null; wait 2>/dev/null' EXIT
sleep 1
kill -0 $server 2>/dev/null || { echo "the test server did not start"; cat "$work/server.log"; exit 1; }
cmake -S . -B "$build" -G Ninja "-DTCOS_VPN_SELFTEST=10.0.2.2:$port" >/dev/null || exit 1
cmake --build "$build" >/dev/null || { echo "the build failed"; exit 1; }
cmake --build "$build" --target vars >/dev/null
scripts/qemu-run.py --build-dir "$build" --timeout "${QEMU_SECONDS:-300}" --idle 0 --quiet || true   # (ends when the selftest does: hardware::QemuTestExit)
grep -a -E "vpn-selftest:|VPN" "$build/debugcon.log" | head -30 || true
kill $server 2>/dev/null; wait $server 2>/dev/null
echo "--- server"; tail -8 "$work/server.log"
fail=0
grep -a -q "vpn-selftest: PASSED" "$build/debugcon.log" || { echo "FAIL: the guest did not pass"; fail=1; }
[ $fail -eq 0 ] && echo "vpn_qemu: PASSED" || echo "vpn_qemu: FAILED"
exit $fail
