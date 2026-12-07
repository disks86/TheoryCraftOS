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
# The machine is started by scripts/qemu-run.py.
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
  # (C:\Windows\SysWOW64\msinfo32.exe: a 32-bit windowed program that stays until its window is closed, which Wine's tests start as a WoW64 process; a file named
  # syswow64-<name> goes to SysWOW64 as <name>)
  if command -v i686-w64-mingw32-gcc >/dev/null; then
    i686-w64-mingw32-gcc -O1 -nostdlib -Wl,--entry=_idle_main@0 -Wl,--subsystem,windows -o "$out/syswow64-msinfo32.exe" tests/windows/idle32.c -lshell32 -luser32 -lkernel32
    files+=("$PWD/$out/syswow64-msinfo32.exe")
  fi
  : > build/debugcon.log
  # (QEMU itself: an older version of this script cached a wrapper as QEMU, which scripts/qemu-run.py now does the work of)
  cmake -S . -B build -DTCOS_USERMODE_DEMO=OFF -DTCOS_WINE_TEST_PROGRAM="$PWD/$out/winerun.exe" "-DTCOS_WINE_TEST_FILES=$(IFS=';'; echo "${files[*]}")" -DQEMU="$(command -v qemu-system-x86_64)" >/dev/null
  cmake --build build -j "$(nproc)" --target esp primary vars >"$out/build.log" 2>&1 || { tail -20 "$out/build.log"; exit 1; }
  # Headless until the program prints WINERUN DONE (the kernel then ends the machine itself), the debug console is silent for ${WINETEST_QUIET:-90} s
  # (a hang: every CPU's registers and local APIC go to build/qemu-hang-dump.txt), or 40 minutes pass.
  case "${WINETEST_GPU:-}" in venus) target=run-gl;; virgl) target=run-virgl;; *) target=run-std;; esac
  scripts/qemu-run.py --build-dir build --target "$target" --until "WINERUN DONE" --idle "${WINETEST_QUIET:-90}" --timeout 2400 --tail 0 > "$out/qemu-run.txt" || true
  head -1 "$out/qemu-run.txt"
  [ -s build/qemu-hang-dump.txt ] && cp build/qemu-hang-dump.txt "$out/hang-dump.txt"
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
