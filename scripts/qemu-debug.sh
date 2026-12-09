#!/usr/bin/env bash
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as published
# by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

# Build, then run QEMU in the foreground. QEMU_GDB=1 opens the gdbstub on :2159 (off by default: QEMU pauses the VM whenever any client connects to it).
# OS output appears on stdout, so run this from an IDE run tab.
set -euo pipefail
cd "$(dirname "$0")/.."
# Build dir: $BUILD_DIR, else the first of build/ or CLion's cmake-build-debug/.
BUILD=${BUILD_DIR:-$(for d in build cmake-build-debug; do [ -f "$d/CMakeCache.txt" ] && echo "$d" && break; done)}

# cmake may not be on PATH (e.g. only bundled with the IDE); the cache knows it.
CMAKE=$(sed -n 's/^CMAKE_COMMAND:INTERNAL=//p' "$BUILD/CMakeCache.txt")
[ -n "${NO_BUILD:-}" ] || "$CMAKE" --build "$BUILD" --target esp vars primary
[ -n "${NO_BUILD:-}" ] || rm -f "$BUILD/debugcon.log"
# The primary disk (FAT32, built by the `primary` target with the Windows libraries in /Windows/Windows/System32). It is persistent: the OS writes to it, and a build only
# puts the libraries on it again. It shows up in the file explorer next to the boot disk, whose contents QEMU only fakes (fat:rw: is a host folder presented as a disk).
DATA_IMG=${DATA_IMG:-$BUILD/primary.img}
# The window shows the guest's picture pixel for pixel (zoom-to-fit=off): a tiling window manager or a resized window would otherwise stretch it by a
# fraction and blur and wobble the text.
# QEMU_GPU: auto (default: gl when this QEMU has virtio-gpu-gl, else std), std (Bochs VGA with 64 MiB of video memory so the larger resolutions fit; QEMU_VGAMEM changes it), virtio (virtio-gpu, 2D scanout) gl (virtio-gpu 3D with Venus - the host's Vulkan -
# when this QEMU has it, else virgl) or virgl (virtio-gpu 3D through the host's OpenGL only; QEMU_HOSTMEM sets Venus's host memory, default 2G).
GPU_CHOICE=${QEMU_GPU:-auto}
if [ "$GPU_CHOICE" = auto ]; then
  if qemu-system-x86_64 -device help 2>/dev/null | grep -q 'virtio-gpu-gl-pci'; then GPU_CHOICE=gl; else GPU_CHOICE=std; fi
fi
case $GPU_CHOICE in
  gl) if qemu-system-x86_64 -device virtio-gpu-gl-pci,help 2>/dev/null | grep -q 'venus='; then GPU_ARGS="-vga none -device virtio-gpu-gl-pci,venus=on,blob=on,hostmem=${QEMU_HOSTMEM:-2G}"; else GPU_ARGS="-vga none -device virtio-gpu-gl-pci"; fi
      DISPLAY_ARGS="gtk,gl=on,zoom-to-fit=off,show-cursor=off,show-menubar=off" ;;
  virgl) GPU_ARGS="-vga none -device virtio-gpu-gl-pci"; DISPLAY_ARGS="gtk,gl=on,zoom-to-fit=off,show-cursor=off,show-menubar=off" ;;
  virtio) GPU_ARGS="-vga none -device virtio-gpu-pci"; DISPLAY_ARGS="gtk,zoom-to-fit=off,show-cursor=off,show-menubar=off" ;;
  std) GPU_ARGS="-vga none -device VGA,vgamem_mb=${QEMU_VGAMEM:-64}"; DISPLAY_ARGS="gtk,zoom-to-fit=off,show-cursor=off,show-menubar=off" ;;
  *) echo "unknown QEMU_GPU=$QEMU_GPU (auto, std, virtio, gl, virgl)" >&2; exit 2 ;;
esac
# QEMU_AUDIO: the host sound backend for the guest's HD Audio codec: auto (default: PipeWire, else PulseAudio, ALSA, SDL, whichever this QEMU has first),
# any QEMU -audiodev driver name (pipewire, pa, alsa, sdl, ...), wav (record to $BUILD/audio.wav, for checking without speakers) or none (discard).
AUDIO_CHOICE=${QEMU_AUDIO:-auto}
if [ "$AUDIO_CHOICE" = auto ]; then
  AUDIO_CHOICE=none
  DRIVERS=$(qemu-system-x86_64 -audiodev help 2>/dev/null || true)
  for d in pipewire pa alsa sdl; do
    if printf '%s\n' "$DRIVERS" | grep -qx "$d"; then AUDIO_CHOICE=$d; break; fi
  done
fi
AUDIO_OPTS=
[ "$AUDIO_CHOICE" != wav ] || AUDIO_OPTS=,path="$BUILD/audio.wav"
# ALSA without poll mode: through the ALSA plugin of PipeWire or PulseAudio the poll descriptor is always ready, and QEMU's HD Audio codec then races
# through the guest's ring and drops nearly all of it (silence on the host). QEMU's own timer feeds the backend instead, as in CMakeLists.txt.
[ "$AUDIO_CHOICE" != alsa ] || AUDIO_OPTS=,out.try-poll=off,in.try-poll=off
echo "QEMU audio backend: $AUDIO_CHOICE" >&2
AUDIO_ARGS="-audiodev $AUDIO_CHOICE,id=snd0$AUDIO_OPTS -device ich9-intel-hda -device hda-duplex,audiodev=snd0"

# The guest gets this machine's own CPU (KVM with -cpu host: every instruction set extension the hardware has, at hardware speed) whenever this user can
# open /dev/kvm, as the CMake run targets do. -cpu host needs KVM, so both or neither; QEMU_ACCEL=tcg forces QEMU's software CPU (10-30 times slower).
ACCEL_ARGS=
if [ "${QEMU_ACCEL:-kvm}" != tcg ] && [ -r /dev/kvm ] && [ -w /dev/kvm ]; then ACCEL_ARGS="-accel kvm -cpu host"; fi
echo "QEMU CPU: ${ACCEL_ARGS:-software emulation (TCG)}" >&2

exec qemu-system-x86_64 $ACCEL_ARGS -machine q35 -smp ${QEMU_SMP:-4} -m 8G -netdev user,id=net0 -device virtio-net-pci,netdev=net0 -rtc base=localtime $GPU_ARGS -device virtio-tablet-pci $AUDIO_ARGS -display ${QEMU_DISPLAY:-$DISPLAY_ARGS} ${QEMU_GDB:+-gdb tcp:127.0.0.1:2159} \
  -qmp unix:"$BUILD/qmp.sock",server=on,wait=off -d guest_errors,unimp -D "$BUILD/qemu-guest.log" \
  -drive if=pflash,format=raw,readonly=on,file="$(sed -n 's/^OVMF_CODE:FILEPATH=//p' "$BUILD/CMakeCache.txt")" \
  -drive if=pflash,format=raw,file="$BUILD/OVMF_VARS.fd" \
  -drive format=raw,file=fat:rw:"$BUILD/esp" \
  -drive if=none,id=data,format=raw,file="$DATA_IMG" -device virtio-blk-pci,drive=data \
  -chardev stdio,id=dbg,logfile="$BUILD/debugcon.log",signal=off \
  -device isa-debugcon,iobase=0x402,chardev=dbg -serial null
