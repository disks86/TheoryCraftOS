/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/Clock/IClock.hpp"
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"

// Checks an NPU against straightforward reference code on the calling core:
// an 8-bit and a floating-point matrix product, then softmax. Logs one line per
// check to the console and returns true if all of them pass.
bool run_npu_demo(hardware::INeuralProcessingUnit& npu, allocators::IAllocator& allocator);

// Throughput of the way the Assistant uses a unit: a kept [rows x columns] 8-bit matrix (a layer's weights) times `vectors` vectors, timed on `npu`
// over several runs, and the same product once with matmul_i8 on `cpu`. The NPU's sums are checked against the CPU's. Two multiply-adds per weight
// and vector: giga-operations per second = 2 * rows * columns * vectors / microseconds / 1000.
struct NpuBenchmark {
  bool ran = false;       // both sides ran
  bool correct = false;   // the NPU's sums equal the CPU's
  uint32_t rows = 0, columns = 0, vectors = 0, runs = 0;
  uint64_t npu_us = 0;    // per run, average
  uint64_t cpu_us = 0;
  uint64_t npu_mops() const { return npu_us ? 2ull * rows * columns * vectors / npu_us : 0; }   // millions of operations a second (operations a microsecond)
  uint64_t cpu_mops() const { return cpu_us ? 2ull * rows * columns * vectors / cpu_us : 0; }
};
NpuBenchmark run_npu_benchmark(hardware::INeuralProcessingUnit& npu, hardware::INeuralProcessingUnit& cpu, allocators::IAllocator& allocator,
                               const hardware::IClock& clock, uint32_t rows, uint32_t columns, uint32_t vectors);
