#!/usr/bin/env bash
# The whole path of the Knowledge Base in the real kernel under QEMU, on the real network: a build with TCOS_KNOWLEDGE_SELFTEST=<library> (default
# nhs.uk_en_medicines, 17 MB) fetches that library from the Kiwix project onto the primary disk (it stays there for the next run), searches it and shows the best
# page. The picture of the window goes to <build>/knowledge.png. TARGET picks the machine (default run-std).
# With the library openfda_en_drug-labels nothing is fetched from the network: the build has a pretended server with a few made-up labels, of which the kernel
# makes its library.
# Uses its own build folder (build/knowledge-qemu). Needs QEMU's user network to reach the internet.
set -euo pipefail
cd "$(dirname "$0")/.."
library=${1:-nhs.uk_en_medicines}
build=${BUILD:-build/knowledge-qemu}
cmake -S . -B "$build" -G "Unix Makefiles" "-DTCOS_KNOWLEDGE_SELFTEST=$library" >/dev/null
make -C "$build" -j"$(nproc)" esp vars primary >"$build/make.log" 2>&1 || { grep -E "error|Error" "$build/make.log" | head -20; tail -5 "$build/make.log"; exit 1; }
# (it ends when the selftest does: hardware::QemuTestExit)
scripts/qemu-run.py --build-dir "$build" --target "${TARGET:-run-std}" --until 'knowledge-selftest: (PASSED|FAILED)' --timeout "${QEMU_SECONDS:-900}" --idle 120 --quiet --screenshot "$(realpath "$build")/knowledge.png" || true
grep -a -E "knowledge-selftest:|panic" "$build/debugcon.log" | grep -v 'knowledge-selftest: \.\.\.' | head -60 || true
grep -a -q "knowledge-selftest: PASSED" "$build/debugcon.log"
