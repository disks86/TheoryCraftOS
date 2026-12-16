#!/usr/bin/env bash
# The PDF Viewer with real files in the real kernel under QEMU: a build with TCOS_PDF_SELFTEST opens each of the PDF files given here (put into the Documents
# folder of its disk first; those of a run before are taken away), looks through it, finds a word and copies it. Pictures of what was shown go to <build>/pdf-N.png.
# Usage: tests/pdf_qemu.sh file.pdf...       TARGET picks the machine (default run-std). Uses its own build folder (build/pdf-qemu). Needs mtools.
set -euo pipefail
[ $# -gt 0 ] || { echo "usage: tests/pdf_qemu.sh file.pdf..." >&2; exit 2; }
files=()
for f in "$@"; do files+=("$(realpath "$f")"); done
cd "$(dirname "$0")/.."
build=${BUILD:-build/pdf-qemu}
cmake -S . -B "$build" -G Ninja -DTCOS_PDF_SELFTEST=ON >/dev/null
cmake --build "$build" --target esp vars primary >"$build/make.log" 2>&1 || { tail -20 "$build/make.log"; exit 1; }
export MTOOLS_SKIP_CHECK=1
mmd -D s -i "$build/primary.img" ::/Desktop ::/Desktop/Documents >/dev/null 2>&1 || true
mdel -i "$build/primary.img" '::/Desktop/Documents/*.pdf' 2>/dev/null || true
mdel -i "$build/primary.img" ::/AppStore/System/system.db 2>/dev/null || true      # (the windows of the run before are not to come back)
mcopy -o -i "$build/primary.img" "${files[@]}" ::/Desktop/Documents/
rm -f "$build"/pdf-*.png
# (it ends when the selftest does: hardware::QemuTestExit)
scripts/qemu-run.py --build-dir "$build" --target "${TARGET:-run-std}" --until 'pdf-selftest: (PASSED|FAILED)' --timeout "${QEMU_SECONDS:-900}" --idle 120 --quiet \
  --screenshot "$(realpath "$build")/pdf.png" --screenshot-at 'pdf-selftest: shown' || true
grep -a -E "pdf-selftest:|^  pages:|panic" "$build/debugcon.log" | head -200 || true
grep -a -q "pdf-selftest: PASSED" "$build/debugcon.log"
