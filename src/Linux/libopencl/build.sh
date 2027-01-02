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
#
# Builds libOpenCL for Linux programs (src/Linux/libopencl/libopencl.c + src/OpenCL/clc.c,
# clc_emit.c, opencl_core.c: the OpenCL 1.2 runtime over Vulkan compute, docs/OpenCL.md):
#   <out-dir>/<cpu>/libOpenCL.a     freestanding, for programs linked with libvulkan.a
#                                   (clang --target=<cpu>-linux-gnu -static ... libOpenCL.a libvulkan.a)
#   <out-dir>/libOpenCL.so.1        shared, for programs of a C library (needs libvulkan.so.1 as built
#                                   by src/Linux/libvulkan/build.sh; built when the host linker finds it)
# Usage: src/Linux/libopencl/build.sh <out-dir> [x86_64|aarch64|riscv64|loongarch64 ...]   (default: x86_64)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
out=${1:?usage: build.sh <out-dir> [cpu ...]}
shift
cpus=("$@")
[ ${#cpus[@]} -gt 0 ] || cpus=(x86_64)
CC=${CC:-clang}
AR=${AR:-llvm-ar}
common=(-std=gnu11 -O2 -ffreestanding -fno-stack-protector -fno-asynchronous-unwind-tables
        -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-missing-field-initializers -Wno-sign-compare)
for cpu in "${cpus[@]}"; do
  case $cpu in
    x86_64) extra=() ;;
    aarch64) extra=(-mno-outline-atomics) ;;
    riscv64) extra=(-march=rv64gc) ;;
    loongarch64) extra=() ;;
    *) echo "build.sh: unknown cpu $cpu" >&2; exit 2 ;;
  esac
  d="$out/$cpu"
  mkdir -p "$d"
  "$CC" --target="$cpu-linux-gnu" "${extra[@]}" "${common[@]}" -fno-pic -I "$root/src/OpenCL" -c "$here/libopencl.c" -o "$d/libopencl.o"
  "$CC" --target="$cpu-linux-gnu" "${extra[@]}" "${common[@]}" -fno-pic -I "$root/src/OpenCL" -c "$root/src/OpenCL/clc.c" -o "$d/clc.o"
  "$CC" --target="$cpu-linux-gnu" "${extra[@]}" "${common[@]}" -fno-pic -I "$root/src/OpenCL" -c "$root/src/OpenCL/clc_emit.c" -o "$d/clc_emit.o"
  "$CC" --target="$cpu-linux-gnu" "${extra[@]}" "${common[@]}" -fno-pic -I "$root/src/OpenCL" -c "$root/src/OpenCL/opencl_core.c" -o "$d/opencl_core.o"
  rm -f "$d/libOpenCL.a"
  "$AR" rcs "$d/libOpenCL.a" "$d/libopencl.o" "$d/clc.o" "$d/clc_emit.o" "$d/opencl_core.o"
done
# Shared library (a C library program loads it in place of the OpenCL ICD loader; it calls
# vkGetInstanceProcAddr of libvulkan.so.1, the TheoryCraftOS Vulkan driver, installed as
# /usr/lib/libvulkan.so.1). Built only when the host linker can link libvulkan.so.1.
HOSTCC=${HOSTCC:-gcc}
if command -v "$HOSTCC" >/dev/null 2>&1; then
  tmp=$(mktemp -d)
  if "$HOSTCC" -std=gnu11 -O2 -fPIC -fvisibility=hidden -DCL_SHARED "${common[@]:2}" -I "$root/src/OpenCL" -c "$here/libopencl.c" -o "$tmp/libopencl.o" 2>/dev/null &&
     "$HOSTCC" -std=gnu11 -O2 -fPIC -fvisibility=hidden -DCL_SHARED "${common[@]:2}" -I "$root/src/OpenCL" -c "$root/src/OpenCL/clc.c" -o "$tmp/clc.o" 2>/dev/null &&
     "$HOSTCC" -std=gnu11 -O2 -fPIC -fvisibility=hidden -DCL_SHARED "${common[@]:2}" -I "$root/src/OpenCL" -c "$root/src/OpenCL/clc_emit.c" -o "$tmp/clc_emit.o" 2>/dev/null &&
     "$HOSTCC" -std=gnu11 -O2 -fPIC -fvisibility=hidden -DCL_SHARED "${common[@]:2}" -I "$root/src/OpenCL" -c "$root/src/OpenCL/opencl_core.c" -o "$tmp/opencl_core.o" 2>/dev/null &&
     "$HOSTCC" -shared -Wl,-soname,libOpenCL.so.1 -Wl,-z,now -o "$out/libOpenCL.so.1" "$tmp/libopencl.o" "$tmp/clc.o" "$tmp/clc_emit.o" "$tmp/opencl_core.o" -Wl,--no-as-needed -l:libvulkan.so.1 2>/dev/null; then
    :
  else
    echo "build.sh: note: libOpenCL.so.1 not linked (libvulkan.so.1 not found for the host linker; libOpenCL.a is built)" >&2
  fi
  rm -rf "$tmp"
fi
