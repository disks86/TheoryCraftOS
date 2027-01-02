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
# Runs tests/OpenCLHostTest.cpp on the development machine: the OpenCL 1.2 runtime and its OpenCL C
# to SPIR-V compiler (src/OpenCL) through the system's Vulkan loader and GPU driver (libvulkan.so.1,
# radv, lavapipe, ...). Checks the SPIR-V modules with spirv-val when it is installed, and runs the
# kernels end to end. Usage: tests/opencl_host.sh
set -euo pipefail
cd "$(dirname "$0")/.."
work=${TMPDIR:-/tmp}/tcos-opencl-host
mkdir -p "$work"
cc=${CC:-gcc}
cxx=${CXX:-g++}
flags=(-std=c11 -O1 -g -Wall -Wextra -I src/OpenCL)
"$cc" "${flags[@]}" -c src/OpenCL/clc.c -o "$work/clc.o"
"$cc" "${flags[@]}" -c src/OpenCL/clc_emit.c -o "$work/clc_emit.o"
"$cc" "${flags[@]}" -c src/OpenCL/opencl_core.c -o "$work/opencl_core.o"
"$cxx" -std=c++17 -O1 -g -Wall -Wextra -I src/OpenCL tests/OpenCLHostTest.cpp "$work/clc.o" "$work/clc_emit.o" "$work/opencl_core.o" -ldl -o "$work/opencl_host_test"
"$work/opencl_host_test"
