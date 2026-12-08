#!/usr/bin/env bash
# Full-screen windows of a Windows program stay on the monitor, on the real kernel and desktop under QEMU: tests/windows/fullscreen.c is the autorun.
# It makes a screen-sized popup, a maximized window, a borderless window over its monitor and, after setting the largest display mode listed (what
# Direct3D 9 and DirectDraw do for exclusive full screen), a popup over the new screen, and checks each one's rectangles. The screen is saved to
# <work>/fullscreen.png while the last window is up: a yellow band must show at each of its four edges. Needs x86_64-w64-mingw32-gcc. Uses its own
# build folder (build-fullscreen-qemu) so the normal build keeps no autorun.
set -euo pipefail
cd "$(dirname "$0")/.."
build=${BUILD:-build-fullscreen-qemu}
work=${TMPDIR:-/tmp}/tcos-fullscreen-qemu
rm -rf "$work"; mkdir -p "$work"
x86_64-w64-mingw32-gcc -O1 -Wall -o "$work/fullscreen.exe" tests/windows/fullscreen.c -luser32 -lgdi32
cmake -S . -B "$build" -G Ninja -DTCOS_AUTORUN=/Windows/fullscreen.exe -DTCOS_AUTORUN_ARGUMENTS=3 -DTCOS_AUTORUN_ELEVATED=OFF >/dev/null
cmake --build "$build" >/dev/null
cmake --build "$build" --target vars >/dev/null
rm -f "$build/primary.img"      # (a fresh disk: no display layout kept from an earlier run)
cmake --build "$build" --target primary >/dev/null
"$build/tools/primary_image" "$build/primary.img" "file:/Windows/fullscreen.exe=$work/fullscreen.exe" >/dev/null
# (the screenshot is taken when the last window is up; the program then ends the machine itself: hardware::QemuTestExit)
scripts/qemu-run.py --build-dir "$build" --until 'fullscreen: shown' --timeout "${QEMU_SECONDS:-120}" --screenshot "$work/fullscreen.png" --quiet || true
shown=$(grep -a -c "fullscreen: shown" "$build/debugcon.log" || true)
scripts/qemu-run.py --build-dir "$build" --timeout "${QEMU_SECONDS:-120}" --quiet || true
grep -a -E "fullscreen:|autorun:|PANIC" "$build/debugcon.log" || echo "no output"
status=0
[ "$shown" -gt 0 ] || status=1
grep -a -q -E "^fullscreen: [0-9]+ checks, 0 failed" "$build/debugcon.log" || status=1
grep -a -q "autorun: ended, result 0, exit code 0x0*2a " "$build/debugcon.log" || status=1
echo "screenshot: $work/fullscreen.png"
[ $status -eq 0 ] && echo "fullscreen qemu: passed" || echo "fullscreen qemu: FAILED"
exit $status
