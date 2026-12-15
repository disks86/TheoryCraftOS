#!/usr/bin/env bash
# The installer's whole story in the real kernel under QEMU (docs/Installer.md): install on a USB stick, start a machine from the stick and install
# from it on that machine's disk, then start the machine from its disk alone. A build with TCOS_INSTALLER_SELFTEST=<system|everything> installs,
# through the same host the wizard uses (src/SystemInstall.cpp), on the first disk it offers each time it starts, and reports to the debug console.
#
#   1. the build's machine (ESP folder, primary.img) and a blank 4 GiB USB stick: the system is installed on the stick;
#   2. the stick alone and a blank 8 GiB virtio disk: the machine starts from the stick (the stick is "/"), and installs on the disk;
#   3. the disk alone: the machine starts from it, with nothing left to install on.
#
# Uses its own build folder (build-installer-qemu); the firmware's variables (OVMF_VARS.fd) are put back as they were at the end.
set -euo pipefail
cd "$(dirname "$0")/.."
what=${1:-system}
build=${BUILD:-build-installer-qemu}
build=$(realpath -m "$build")   # (QEMU runs in the build folder: the images need absolute paths)
seconds=${QEMU_SECONDS:-900}
cmake -S . -B "$build" -G Ninja "-DTCOS_INSTALLER_SELFTEST=$what" >/dev/null
cmake --build "$build" >/dev/null
cmake --build "$build" --target vars >/dev/null
stick="$build/installer-stick.img"
disk="$build/installer-disk.img"
rm -f "$stick" "$disk"
truncate -s 4G "$stick"
truncate -s 8G "$disk"
cp "$build/OVMF_VARS.fd" "$build/OVMF_VARS.fd.installer-backup"
trap 'mv -f "$build/OVMF_VARS.fd.installer-backup" "$build/OVMF_VARS.fd"' EXIT
usb_stick=(-device qemu-xhci,id=xhci -drive "if=none,id=stick,format=raw,file=$stick" -device usb-storage,bus=xhci.0,drive=stick,removable=on)
machine_disk=(-drive "if=none,id=disk,format=raw,file=$disk" -device virtio-blk-pci,drive=disk)

run() {   # run <name> <qemu-run.py options and -- QEMU arguments>
  local name=$1
  shift
  echo "== $name"
  local status=0
  scripts/qemu-run.py --build-dir "$build" --timeout "$seconds" --idle 300 --quiet "$@" || status=$?
  cp "$build/debugcon.log" "$build/installer-$name.log"
  grep -a -E "installer-selftest:|installer:|Boot: " "$build/installer-$name.log" | grep -v "stage copying" | head -40 || true
  grep -a -q "installer-selftest: PASSED" "$build/installer-$name.log" || { echo "installer_qemu: $name failed (qemu-run status $status)"; exit 1; }
}

run stick -- "${usb_stick[@]}"
run from-stick --no-disks -- "${usb_stick[@]}" "${machine_disk[@]}"
grep -a -q "installer-selftest: the system runs from disk .*(removable)" "$build/installer-from-stick.log" || { echo "installer_qemu: the stick was not the system's disk"; exit 1; }
run from-disk --no-disks -- "${machine_disk[@]}"
grep -a -q "started from GPT partition 1" "$build/installer-from-disk.log" || { echo "installer_qemu: the firmware did not name the installed partition"; exit 1; }
grep -a -q "installer-selftest: no disk to install on" "$build/installer-from-disk.log" || { echo "installer_qemu: the installed disk was offered for installing"; exit 1; }
echo "installer_qemu: PASSED"
