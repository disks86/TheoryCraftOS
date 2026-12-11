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
# Media Foundation's platform (mfplat.dll) on the real kernel under QEMU: tests/windows/mfplattest.c is started by the kernel's autorun and checks the
# platform's lifetime, attributes, media types, buffers (memory, 2D, Direct3D 11 textures), samples, events, work queues, the DXGI device manager and the
# registry of transforms. BITS=32 builds the program for i386, so that it runs on the 32-bit mfplat.dll under WoW64.
# The machine has the standard VGA card (the kernel's CPU renderer is the Direct3D 11 device); ELEVATED=ON runs the program with an administrator's
# token (MFTRegister writes HKEY_CLASSES_ROOT; the test passes either way).
# Passes if every check of the program passes and the autorun sees it end with exit code 42.
# Uses its own build folder (build-mfplat-qemu) so the normal build keeps no autorun.
# Usage: [BITS=32] tests/mfplat_qemu.sh
set -euo pipefail
cd "$(dirname "$0")/.."
build=${BUILD:-build-mfplat-qemu}
work=${TMPDIR:-/tmp}/tcos-mfplat-qemu
bits=${BITS:-64}
program=mfplattest
mkdir -p "$work"
if [ "$bits" = 32 ]; then cc=i686-w64-mingw32-gcc; else cc=x86_64-w64-mingw32-gcc; fi
$cc -O1 -Wall -Wextra -Wno-unused-parameter -o "$work/$program.exe" "tests/windows/$program.c" -lmfplat -lmfuuid -ld3d11 -ld3d9 -lole32 -luuid -ldxguid -lstrmiids
cmake -S . -B "$build" -G Ninja "-DTCOS_AUTORUN=/Windows/$program.exe" "-DTCOS_AUTORUN_ARGUMENTS=" "-DTCOS_AUTORUN_ELEVATED=${ELEVATED:-OFF}" "-DTCOS_TRACE_SERVICE_FAILURES=${TRACE:-OFF}" \
  "-DTCOS_GPU_BACKEND=AUTO" >/dev/null
cmake --build "$build" -j "${JOBS:-8}" >"$work/build.log" 2>&1 || { tail -30 "$work/build.log"; exit 1; }
cmake --build "$build" --target vars >/dev/null
"$build/tools/primary_image" "$build/primary.img" "file:/Windows/$program.exe=$work/$program.exe" >/dev/null
# (headless; ends when the program does: hardware::QemuTestExit)
scripts/qemu-run.py --build-dir "$build" --target run-std --timeout "${QEMU_SECONDS:-240}" --quiet || true
grep -a -E "^$program: FAILED|^$program:   \(|^$program: [0-9]* checks|autorun:|PANIC|user program:" "$build/debugcon.log" || echo "no output from $program"
status=0
grep -a -q -E "^$program: [0-9]* checks, 0 failed" "$build/debugcon.log" || status=1
grep -a -q -E "autorun: ended, result 0, exit code 0x0*2a " "$build/debugcon.log" || status=1
[ $status -eq 0 ] && echo "mfplat qemu ($bits-bit): passed" || echo "mfplat qemu ($bits-bit): FAILED"
exit $status
