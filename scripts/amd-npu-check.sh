#!/bin/sh
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Runs the programs of this tree's NPU compiler on a Ryzen AI 300 or Max under Linux, through Linux's amdxdna driver, and compares the results with the CPU's.
# See docs/AmdNpu.md.   scripts/amd-npu-check.sh [--simulate] [device, default /dev/accel/accel0]
set -e
cd "$(dirname "$0")/.."
mkdir -p build/amd-npu-check
npu=src/Hardware/NeuralProcessingUnit/AMD
${CXX:-g++} -std=c++20 -O2 -march=native -Wall -Wextra -Isrc -Itests -o build/amd-npu-check/check tests/AmdNpuLinuxCheck.cpp tests/KernelStubs.cpp $npu/Compiler/*.cpp
# The driver pins the buffers (64 MB and more); many systems allow less by default.
ulimit -l unlimited 2>/dev/null || echo "note: 'ulimit -l' is $(ulimit -l) KiB and could not be raised; if a buffer is refused, raise the memlock limit"
exec build/amd-npu-check/check "$@"
