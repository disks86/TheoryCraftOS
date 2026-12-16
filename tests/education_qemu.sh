#!/usr/bin/env bash
# The whole path of Education in the real kernel under QEMU, on the real network: a build with TCOS_EDUCATION_SELFTEST=<channel> (default Aflatoun Academy, of
# which about 10 MB are fetched) gets that channel's table of contents from Kolibri Studio onto the primary disk (it stays there for the next run), then the
# smallest lesson of each kind, and opens each; the video and the recording are played. The picture of the last one goes to <build>/education.png.
# TARGET picks the machine (default run-std).
# Uses its own build folder (build/education-qemu). Needs QEMU's user network to reach the internet.
set -euo pipefail
cd "$(dirname "$0")/.."
channel=${1:-8a2d480dbc9b53408c688e8188326b16}
build=${BUILD:-build/education-qemu}
cmake -S . -B "$build" -G "Unix Makefiles" "-DTCOS_EDUCATION_SELFTEST=$channel" >/dev/null
make -C "$build" -j"$(nproc)" esp vars primary >"$build/make.log" 2>&1 || { grep -E "error|Error" "$build/make.log" | head -20; tail -5 "$build/make.log"; exit 1; }
# (it ends when the selftest does: hardware::QemuTestExit)
scripts/qemu-run.py --build-dir "$build" --target "${TARGET:-run-std}" --until 'education-selftest: (PASSED|FAILED)' --timeout "${QEMU_SECONDS:-900}" --idle 120 --quiet --screenshot "$(realpath "$build")/education.png" || true
grep -a -E "education-selftest:|panic" "$build/debugcon.log" | grep -v 'education-selftest: \.\.\.' | head -60 || true
grep -a -q "education-selftest: PASSED" "$build/debugcon.log"
