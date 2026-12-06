#!/usr/bin/env bash
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as published
# by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# Runs Wine's tests (tests/windows/wine) of some DLLs in QEMU and summarises the result.
#   scripts/winetest.sh <dll> [test ...]     e.g. scripts/winetest.sh ntdll large_int rtl
# Builds the tests into build/winetests, boots the OS headless with tests/windows/winerun.exe as the program (TCOS_WINE_TEST_PROGRAM) and the tests next to it, and writes
# the output to build/winetests/<dll>.log and a summary (checks failed per test) to the terminal. Do not run two at once: they share the build directory.
# WINETEST_GPU=venus boots with QEMU's virtio-gpu-gl 3D device (headless) with Venus, the host's Vulkan (the run-gl target), and WINETEST_GPU=virgl with virgl only
# (the host's OpenGL; run-virgl), instead of the standard VGA card.
set -euo pipefail
cd "$(dirname "$0")/.."
dll=$1; shift
out=build/winetests
mkdir -p "$out"
python3 tests/windows/wine.py build "$out" "$dll" >/dev/null
cc=${CC:-x86_64-w64-mingw32-gcc}
$cc -O1 -o "$out/winerun.exe" tests/windows/winerun.c
if [ $# -gt 0 ]; then tests=("$@"); else tests=($(cd "$out" && ls "${dll}"_*.exe | sed "s/^${dll}_//; s/\.exe$//")); fi
# Runs the tests in rounds: a test that hangs the whole machine (a stalled debug console for 90 s) is recorded and the round restarts with the tests after it.
pending=()
for t in "${tests[@]}"; do pending+=("$t"); done
: > "$out/$dll.log"
rm -f "$out/$dll.hang"
round=0
while [ ${#pending[@]} -gt 0 ] && [ $round -lt 40 ]; do
  round=$((round+1))
  files=()
  : > "$out/winerun.txt"
  [ -n "${WINETEST_ENV:-}" ] && echo "!$WINETEST_ENV" >> "$out/winerun.txt"
  names=()
  for t in "${pending[@]}"; do
    # "name@VAR=value" runs the test with an environment variable set (WINETEST_DEBUG=2 for traces, or one a test of your own reads)
    env_part=""; name=$t; case "$t" in *@*) env_part=${t#*@}; name=${t%%@*};; esac
    [ -f "$out/${dll}_$name.exe" ] || { echo "no program for $dll $name"; continue; }
    case " ${files[*]:-} " in *" $PWD/$out/${dll}_$name.exe "*) ;; *) files+=("$PWD/$out/${dll}_$name.exe");; esac
    [ -n "$env_part" ] && echo "!$env_part" >> "$out/winerun.txt"
    echo "${dll}_$name.exe" >> "$out/winerun.txt"
    names+=("$name")
  done
  [ ${#names[@]} -eq 0 ] && break
  files+=("$PWD/$out/winerun.txt")
  # kernel32 tests load a program from System32 (winver.exe) as a library: any program image will do
  cp "$out/winerun.exe" "$out/winver.exe"; files+=("$PWD/$out/winver.exe")
  cp "$out/winerun.exe" "$out/explorer.exe"; files+=("$PWD/$out/explorer.exe")      # (C:\Windows\explorer.exe: another program image to load)
  cp "$out/winerun.exe" "$out/regedit.exe"; files+=("$PWD/$out/regedit.exe")      # (C:\Windows\regedit.exe: a program file the file tests open)
  # more files for System32 (programs the tests start, say procchild.exe), given with WINETEST_EXTRA="path path ..."
  for extra in ${WINETEST_EXTRA:-}; do files+=("$extra"); done
  cp "$out/winerun.exe" "$out/iexplore.exe"; files+=("$PWD/$out/iexplore.exe")      # (C:\Program Files\Internet Explorer\iexplore.exe: a program the process tests start)
  # (C:\Windows\SysWOW64\msinfo32.exe: a 32-bit program that stays until it is ended, which ntdll's exception test starts as a WoW64 process; a file named
  # syswow64-<name> goes to SysWOW64 as <name>)
  if command -v i686-w64-mingw32-gcc >/dev/null; then
    i686-w64-mingw32-gcc -O1 -nostdlib -Wl,--entry=_idle_main@0 -Wl,--subsystem,windows -o "$out/syswow64-msinfo32.exe" tests/windows/idle32.c -luser32 -lkernel32
    files+=("$PWD/$out/syswow64-msinfo32.exe")
  fi
  cat > "$out/qemu.sh" <<'QEMU'
#!/usr/bin/env bash
# (CMake's questions - which devices, which properties of virtio-gpu-gl - go to QEMU as they are)
case "$*" in *help*) exec /usr/bin/qemu-system-x86_64 "$@" ;; esac
# Runs QEMU without a display until the program prints WINERUN DONE, the debug console is silent for ${WINETEST_QUIET:-90} s, or 40 minutes pass; then stops it.
log=$(dirname "$0")/../debugcon.log
mon=/tmp/tcos-qemu-mon-$$.sock
rm -f "$mon"
# (the QMP socket of the run target is left out: its path is too long for QEMU when the checkout is deep, and nothing here uses it)
args=(); skip=0
# (with WINETEST_GPU=venus or virgl the 3D target's window becomes egl-headless: virgl 3D with no display)
for a in "$@"; do if [ $skip = 1 ]; then skip=0; elif [ "$a" = -qmp ]; then skip=1; else case "$a" in gtk,gl=on*) a=egl-headless;; esac; args+=("$a"); fi; done
/usr/bin/qemu-system-x86_64 -display none -enable-kvm -cpu host -monitor unix:"$mon",server,nowait "${args[@]}" >/dev/null 2>"$(dirname "$0")/qemu-err.txt" &
pid=$!
n=0; quiet=0; last=0
while kill -0 $pid 2>/dev/null && [ $n -lt 2400 ]; do
  grep -q "WINERUN DONE" "$log" 2>/dev/null && break
  size=$(stat -c %s "$log" 2>/dev/null || echo 0)
  if grep -q "=== .* start" "$log" 2>/dev/null; then
    if [ "$size" = "$last" ]; then quiet=$((quiet+1)); else quiet=0; last=$size; fi
    if [ $quiet -ge ${WINETEST_QUIET:-90} ]; then
      # Hung: ask the QEMU monitor where every CPU is (registers, twice a second apart) so the stall can be located in the kernel (image base is in the log)
      { echo "--- HANG DUMP (qemu monitor) ---"; grep -a TCOS_IMAGE_BASE "$log" | head -1
        for i in 1 2; do (echo "info registers -a"; sleep 1) | socat - UNIX-CONNECT:"$mon" 2>/dev/null; done
        # (and each core's local APIC: an interrupt left in service, or a stopped timer, keeps that core's timeouts from ever ending)
        for c in 0 1 2 3 4 5 6 7; do (echo "cpu $c"; echo "info lapic"; sleep 1) | socat - UNIX-CONNECT:"$mon" 2>/dev/null; done; } > "$(dirname "$0")/hang-dump.txt" 2>&1
      break
    fi
  fi
  sleep 1; n=$((n+1))
done
kill $pid 2>/dev/null
wait $pid 2>/dev/null
exit 0
QEMU
  chmod +x "$out/qemu.sh"
  : > build/debugcon.log
  cmake -S . -B build -DTCOS_USERMODE_DEMO=OFF -DTCOS_WINE_TEST_PROGRAM="$PWD/$out/winerun.exe" "-DTCOS_WINE_TEST_FILES=$(IFS=';'; echo "${files[*]}")" -DQEMU="$PWD/$out/qemu.sh" >/dev/null
  cmake --build build -j "$(nproc)" --target esp primary vars >"$out/build.log" 2>&1 || { tail -20 "$out/build.log"; exit 1; }
  if [ "${WINETEST_GPU:-}" = venus ]; then cmake --build build --target run-gl >/dev/null 2>&1 || true; elif [ "${WINETEST_GPU:-}" = virgl ]; then cmake --build build --target run-virgl >/dev/null 2>&1 || true; else cmake --build build --target run-std >/dev/null 2>&1 || true; fi
  [ -s "$out/hang-dump.txt" ] && { cat "$out/hang-dump.txt" >> "$out/$dll.hang"; rm -f "$out/hang-dump.txt"; }
  sed -n '/Windows test program/,$p' build/debugcon.log | { grep -av "^\[" || true; } | { grep -av "^  \(test program\|Windows test program\)" || true; } >> "$out/$dll.log"      # (-a: a console test writes control characters)
  # the tests that did not start in this round are the next round's; the one that started and never ended is recorded as hung
  last_started=$(grep "^=== .* start" build/debugcon.log | tail -1 | sed 's/^=== \(.*\) start$/\1/')
  if grep -q "WINERUN DONE" build/debugcon.log; then pending=(); break; fi
  if [ -z "$last_started" ]; then echo "round $round: nothing started"; break; fi
  echo "=== $last_started HUNG (the machine stopped answering)" >> "$out/$dll.log"
  rest=(); seen=0
  for t in "${pending[@]}"; do
    name=${t%%@*}
    if [ $seen -eq 1 ]; then rest+=("$t"); fi
    [ "${dll}_$name.exe" = "$last_started" ] && seen=1
  done
  pending=("${rest[@]:-}")
  [ "${pending[0]:-}" = "" ] && pending=()
done
# a summary: per test, the failed checks (lines "Test failed"), the todo that failed, and the exit state
awk '/^=== .* start/{name=$2} /Test failed|Test succeeded inside todo/{f[name]++} /^[^ ]*:[0-9]+:.*Tests? (failed|succeeded)/{} /^=== .* (exit|timeout|did not|HUNG)/{st[$2]=$0} END{for(n in st) printf "%-40s failed checks %-5d %s\n", n, f[n], st[n]}' "$out/$dll.log" | sort
grep -c "WINERUN DONE" "$out/$dll.log" | sed 's/^1$/finished/; s/^0$/DID NOT FINISH/'
