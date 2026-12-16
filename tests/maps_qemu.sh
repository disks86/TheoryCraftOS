#!/usr/bin/env bash
# The whole path of Maps in the real kernel under QEMU, on the real network: a build with TCOS_MAPS_SELFTEST=<map> (default hawaii, 30 MB) fetches the overview
# of the world (45 MB), that map and a small area out of the map of the world onto the primary disk (the first two stay there for the next run), shows and
# searches them and deletes the area again. The picture of the window goes to <build>/maps.png. TARGET picks the machine (default run-std).
# Uses its own build folder (build/maps-qemu). Needs QEMU's user network to reach the internet.
set -euo pipefail
cd "$(dirname "$0")/.."
map=${1:-hawaii}
build=${BUILD:-build/maps-qemu}
cmake -S . -B "$build" -G "Unix Makefiles" "-DTCOS_MAPS_SELFTEST=$map" >/dev/null
make -C "$build" -j"$(nproc)" esp vars primary >"$build/make.log" 2>&1 || { tail -20 "$build/make.log"; exit 1; }
# (it ends when the selftest does: hardware::QemuTestExit)
scripts/qemu-run.py --build-dir "$build" --target "${TARGET:-run-std}" --until 'maps-selftest: (PASSED|FAILED)' --timeout "${QEMU_SECONDS:-1800}" --idle 120 --quiet --screenshot "$(realpath "$build")/maps.png" || true
grep -a -E "maps-selftest:|panic" "$build/debugcon.log" | grep -v 'maps-selftest: \.\.\.' | head -60 || true
grep -a -q "maps-selftest: PASSED" "$build/debugcon.log"
