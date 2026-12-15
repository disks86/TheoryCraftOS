#!/usr/bin/env bash
# Makes a USB stick image of TheoryCraftOS (docs/Installer.md): an installed system (GPT, an EFI system partition with the kernel and the
# microcode, and a primary partition with the system folders), made by the installer's own engine from the build (the usb-image target,
# tools/InstallImage.cpp). Write it to a stick with dd, start a computer from the stick, and install from there with "Install TheoryCraftOS...".
#
# Usage: scripts/make-usb-image.sh [--build-dir DIR] [--size SIZE] [--output FILE]
#   --build-dir DIR   the CMake build folder (default: build, or $BUILD_DIR); configured first if it is not yet
#   --size SIZE       the image's size, at least 2G (default: the build's TCOS_USB_IMAGE_SIZE, 4G). The partitions fill the image, not the stick:
#                     to use a whole stick, install on it from a running system instead.
#   --output FILE     where the image goes (default: <build>/tcos-usb.img)
# The image file is sparse: it takes on disk only the space of what is written to it (about 450 MB).
set -euo pipefail
cd "$(dirname "$0")/.."

build=${BUILD_DIR:-build}
size=""
output=""
usage() { sed -n '6,11p' "$0" | sed 's/^# \{0,1\}//'; }
while [ $# -gt 0 ]; do
  case $1 in
    --build-dir) build=${2:?--build-dir needs a folder}; shift 2 ;;
    --size) size=${2:?--size needs a size, such as 4G}; shift 2 ;;
    --output) output=${2:?--output needs a file}; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "make-usb-image: unknown argument $1" >&2; usage >&2; exit 2 ;;
  esac
done
if [ -n "$size" ] && ! [[ $size =~ ^[0-9]+[MmGg]$ ]]; then
  echo "make-usb-image: the size $size is not a number of megabytes or gigabytes, such as 4G or 8192M" >&2
  exit 2
fi

# The build: configured if it is not yet. A size asked for is used for this image only: the build's own setting is put back afterwards.
if [ ! -f "$build/CMakeCache.txt" ]; then
  generator=()
  command -v ninja >/dev/null && generator=(-G Ninja)
  cmake -S . -B "$build" "${generator[@]}"
fi
if [ -n "$size" ]; then
  previous=$(sed -n 's/^TCOS_USB_IMAGE_SIZE:STRING=//p' "$build/CMakeCache.txt")
  trap 'cmake -S . -B "$build" "-DTCOS_USB_IMAGE_SIZE=${previous:-4G}" >/dev/null' EXIT
  cmake -S . -B "$build" "-DTCOS_USB_IMAGE_SIZE=$size" >/dev/null
fi
cmake --build "$build" --target usb-image

image="$build/tcos-usb.img"
if [ ! -s "$image" ]; then
  echo "make-usb-image: the build made no $image" >&2
  exit 1
fi
if [ -n "$output" ] && [ "$(realpath -m "$output")" != "$(realpath -m "$image")" ]; then
  mkdir -p "$(dirname "$output")"
  mv -f "$image" "$output"
  image=$output
fi

# A check of the partition table, where the tool is there (it is in an sbin folder, often not on the PATH).
sfdisk=$(command -v sfdisk || { [ -x /usr/sbin/sfdisk ] && echo /usr/sbin/sfdisk; } || { [ -x /sbin/sfdisk ] && echo /sbin/sfdisk; } || true)
if [ -n "$sfdisk" ] && ! "$sfdisk" -V "$image" >/dev/null 2>&1; then
  echo "make-usb-image: the partition table of $image does not check out:" >&2
  "$sfdisk" -V "$image" >&2 || true
  exit 1
fi

cat <<EOF

$(realpath "$image") is ready ($(du -h --apparent-size "$image" | cut -f1), $(du -h "$image" | cut -f1) used on disk).
To write it to a USB stick, find the stick's device (lsblk shows it, for example /dev/sdb; not a partition such as /dev/sdb1), then:

  sudo dd if=$(realpath "$image") of=/dev/sdX bs=4M conv=fsync status=progress

Everything on the stick is erased. Check the device name first: dd overwrites whatever it is given.
EOF
