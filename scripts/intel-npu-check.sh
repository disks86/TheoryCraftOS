#!/bin/sh
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Runs the programs of this tree's compiler for Intel NPUs on a Meteor, Arrow or Lunar Lake under Linux, through Linux's intel_vpu driver, and compares the results
# with the CPU's. See docs/IntelNpu.md.   scripts/intel-npu-check.sh [--simulate] [device, default /dev/accel/accel0]
set -e
cd "$(dirname "$0")/.."
mkdir -p build/intel-npu-check
${CXX:-g++} -std=c++20 -O2 -march=native -Wall -Wextra -Isrc -Itests -o build/intel-npu-check/check tests/IntelNpuLinuxCheck.cpp tests/KernelStubs.cpp \
  src/Hardware/NeuralProcessingUnit/Intel/Compiler/*.cpp
exec build/intel-npu-check/check "$@"
