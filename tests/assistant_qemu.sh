#!/usr/bin/env bash
# The Assistant's whole path in the real kernel under QEMU, on the real network: a build with TCOS_ASSISTANT_SELFTEST=<model> (default smollm2:135m, 271 MB)
# fetches the model from the Ollama library with the kernel's HTTP client onto the primary disk (it stays there for the next run), loads it and asks it
# questions; one that sees (hf.co/ggml-org/SmolVLM-256M-Instruct-GGUF:Q8_0, 279 MB) is also shown a picture. TARGET picks the machine: run-gl (a GPU through the host's Vulkan; the default), run-virgl or run-std (no 3D engine: the model runs on the CPU);
# CPU=ON uses the processor even where there is a GPU; MEMORY=<MB> lets the model take only that much of the device (less than it has: it is streamed). Passes if the answers hold what they should.
# Uses its own build folder (build/assistant-qemu). Needs QEMU's user network to reach the internet the first time.
set -euo pipefail
cd "$(dirname "$0")/.."
model=${1:-smollm2:135m}
build=${BUILD:-build/assistant-qemu}
cmake -S . -B "$build" -G "Unix Makefiles" "-DTCOS_ASSISTANT_SELFTEST=$model" "-DTCOS_ASSISTANT_SELFTEST_CPU=${CPU:-OFF}" "-DTCOS_ASSISTANT_SELFTEST_MEMORY=${MEMORY:-0}" >/dev/null
make -C "$build" -j"$(nproc)" esp vars primary >"$build/make.log" 2>&1 || { tail -20 "$build/make.log"; exit 1; }
# (it ends when the selftest does: hardware::QemuTestExit)
scripts/qemu-run.py --build-dir "$build" --target "${TARGET:-run-gl}" --until 'assistant-selftest: (PASSED|FAILED)' --timeout "${QEMU_SECONDS:-1800}" --idle 120 --quiet --screenshot "$(realpath "$build")/assistant.png" || true
grep -a -E "assistant-selftest:|^Graphics|panic" "$build/debugcon.log" | grep -v 'assistant-selftest: \.\.\.' | head -60 || true
grep -a -q "assistant-selftest: PASSED" "$build/debugcon.log"
