#!/usr/bin/env bash
# The web browser in the real kernel under QEMU: a build with TCOS_BROWSER_SELFTEST writes its test pages (src/Desktop/BrowserSelfTest.cpp) to
# /AppStore/WebBrowser/SelfTest and opens each in a browser window, as a user would: event handlers, form controls, fixed and sticky boxes, <foreignObject>,
# pictures far from the window and the origin-clean flag of canvases. What a page needs a person for (clicks, typing, the wheel) is done with the window's mouse and keyboard. Nothing is
# fetched from the network. The picture of the last page goes to <build>/browser.png.
# TARGET picks the machine (default run-std). Uses its own build folder (build/browser-qemu).
set -euo pipefail
cd "$(dirname "$0")/.."
build=${BUILD:-build/browser-qemu}
cmake -S . -B "$build" -G "Unix Makefiles" -DTCOS_BROWSER_SELFTEST=ON >/dev/null
make -C "$build" -j"$(nproc)" esp vars primary >"$build/make.log" 2>&1 || { grep -E "error|Error" "$build/make.log" | head -20; tail -5 "$build/make.log"; exit 1; }
# (it ends when the selftest does: hardware::QemuTestExit)
scripts/qemu-run.py --build-dir "$build" --target "${TARGET:-run-std}" --until 'browser-selftest: (PASSED|FAILED)' --timeout "${QEMU_SECONDS:-900}" --idle 180 --quiet --screenshot "$(realpath "$build")/browser.png" || true
grep -a -E "browser-selftest:|panic" "$build/debugcon.log" | head -80 || true
grep -a -q "browser-selftest: PASSED" "$build/debugcon.log"
