#!/usr/bin/env bash
# The Video Editor in the real kernel under QEMU: a build with TCOS_VIDEO_EDITOR_SELFTEST makes a clip and a sound, puts them on the timeline of a new
# project, plays it (the player's thread and the mixer), exports it as an MP4 video (the export's thread), reads the video back, and saves and opens the
# project. The picture of the end goes to <build>/video-editor.png. TARGET picks the machine (default run-std).
# Uses its own build folder (build/video-editor-qemu).
set -euo pipefail
cd "$(dirname "$0")/.."
build=${BUILD:-build/video-editor-qemu}
cmake -S . -B "$build" -G "Unix Makefiles" -DTCOS_VIDEO_EDITOR_SELFTEST=ON >/dev/null
make -C "$build" -j"$(nproc)" esp vars primary >"$build/make.log" 2>&1 || { grep -E "error|Error" "$build/make.log" | head -20; tail -5 "$build/make.log"; exit 1; }
# (it ends when the selftest does: hardware::QemuTestExit)
scripts/qemu-run.py --build-dir "$build" --target "${TARGET:-run-std}" --until 'video-editor-selftest: (PASSED|FAILED)' --timeout "${QEMU_SECONDS:-900}" --idle 180 --quiet \
  --screenshot-at 'video-editor-selftest: shown: the project again' --screenshot "$(realpath "$build")/video-editor.png" || true
grep -a -E "video-editor-selftest:|^  (played|exported|bytes)|panic" "$build/debugcon.log" | head -60 || true
grep -a -q "video-editor-selftest: PASSED" "$build/debugcon.log"
