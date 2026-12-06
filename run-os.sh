#!/usr/bin/env bash
# Builds TheoryCraftOS (x86_64 UEFI) and boots it in a QEMU window for manual testing.
#
#   ./run-os.sh                    configure if needed, build, boot with the default display (virtio-gpu 3D when available)
#   ./run-os.sh --std              boot with the standard VGA card (software rendering)
#   ./run-os.sh --gl | --virgl     boot with the virtio-gpu 3D device (Venus or virgl), or virgl only
#   ./run-os.sh --display gtk      show the 3D device in QEMU's GTK window instead of its SDL window (sdl, the default, or gtk)
#   ./run-os.sh --build-dir DIR    use another build directory (default: build-manual)
#   ./run-os.sh --clean            delete the build directory first and build from scratch
#   ./run-os.sh --no-build         boot what is already built (still refreshes the ESP and primary disk image)
#   ./run-os.sh --tcg              emulate the CPU in software instead of using KVM
#
# The OS debug output appears in this terminal and in <build-dir>/debugcon.log. Close the QEMU window (or press
# Ctrl+C here) to stop. Test-only build options (autorun programs, self-tests, Wine test programs, debugger wait) are
# switched off so the machine boots to the normal desktop. The default build directory is its own, so the test scripts,
# which reconfigure build/, do not change what this script boots.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build_dir="$root/build-manual"
target=run
clean=0
build=1
tcg=0
gl_display=""

usage() { sed -n '2,16p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --std) target=run-std ;;
        --gl) target=run-gl ;;
        --virgl) target=run-virgl ;;
        --display)
            [[ $# -ge 2 ]] || { echo "--display needs gtk or sdl" >&2; exit 2; }
            case "$2" in
                gtk) gl_display="gtk,gl=on,show-cursor=off,show-menubar=off" ;;
                sdl) gl_display="sdl,gl=on,show-cursor=off" ;;
                *) echo "--display: gtk or sdl, not $2" >&2; exit 2 ;;
            esac
            shift ;;
        --build-dir)
            [[ $# -ge 2 ]] || { echo "--build-dir needs a directory" >&2; exit 2; }
            build_dir="$(realpath -m "$2")"; shift ;;
        --clean) clean=1 ;;
        --no-build) build=0 ;;
        --tcg) tcg=1 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

for tool in cmake qemu-system-x86_64; do
    command -v "$tool" >/dev/null || { echo "missing required tool: $tool" >&2; exit 1; }
done

# Without a window backend (gtk or sdl) QEMU falls back to a VNC server on localhost:5900 and shows nothing. Debian and Ubuntu ship the
# backends in qemu-system-gui, and the virtio-gpu 3D device the default run uses in qemu-system-modules-opengl.
displays="$(qemu-system-x86_64 -display help 2>/dev/null)"
if ! grep -qxE 'gtk|sdl' <<<"$displays"; then
    echo "This QEMU cannot open a window: its display backends are $(grep -xE '[a-z0-9-]+' <<<"$displays" | tr '\n' ' ')" >&2
    if command -v apt-get >/dev/null; then
        echo "Install the window backends (and the 3D virtio-gpu device) with:" >&2
        echo "    sudo apt install qemu-system-gui qemu-system-modules-opengl" >&2
    else
        echo "Install your distribution's QEMU GTK or SDL display package." >&2
    fi
    exit 1
fi

# The 3D device's window: SDL unless asked otherwise. QEMU's GTK window shows the boot console but never the guest's 3D scanouts (the desktop) on
# some hosts; SDL shows them.
if [[ -z "$gl_display" ]]; then
    if grep -qx sdl <<<"$displays"; then gl_display="sdl,gl=on,show-cursor=off"; else gl_display="gtk,gl=on,show-cursor=off,show-menubar=off"; fi
fi

if [[ $clean -eq 1 && -d "$build_dir" ]]; then
    echo "==> Removing $build_dir"
    rm -rf -- "$build_dir"
fi

qemu_bin="$(command -v qemu-system-x86_64)"
if [[ $tcg -eq 1 ]]; then
    # The cmake run targets add KVM when /dev/kvm is usable; QEMU named through a symlink skips that check.
    mkdir -p "$build_dir"
    ln -sf "$qemu_bin" "$build_dir/qemu-tcg"
    qemu_bin="$build_dir/qemu-tcg"
fi

# A new build directory uses Ninja when it is installed; an existing one keeps the generator it was made with.
generator=()
if [[ ! -f "$build_dir/CMakeCache.txt" ]] && command -v ninja >/dev/null; then
    generator=(-G Ninja)
fi

echo "==> Configuring $build_dir"
cmake -S "$root" -B "$build_dir" "${generator[@]}" \
    -DCMAKE_TOOLCHAIN_FILE="$root/cmake/toolchain-x86_64-uefi.cmake" \
    -DTCOS_ARCH=x86_64 \
    -DQEMU="$qemu_bin" \
    -DTCOS_QEMU_GL_DISPLAY="$gl_display" \
    -DTCOS_AUTORUN= \
    -DTCOS_APPMAN_SELFTEST= \
    -DTCOS_WINGET_SELFTEST= \
    -DTCOS_WINGET_SELFTEST_RUN=OFF \
    -DTCOS_SELFTESTS=OFF \
    -DTCOS_WINE_TEST_PROGRAM= \
    -DTCOS_WINE_TEST_FILES= \
    -DTCOS_DEBUG_WAIT_SECS=0 >/dev/null

if [[ $build -eq 1 ]]; then
    echo "==> Building"
    cmake --build "$build_dir" --parallel "$(nproc)"
fi

echo "==> Booting in QEMU ($target). OS output follows; it is also in $build_dir/debugcon.log"
exec cmake --build "$build_dir" --target "$target"
