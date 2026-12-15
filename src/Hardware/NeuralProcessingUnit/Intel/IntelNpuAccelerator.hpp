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
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Intel/Compiler/VpuMatmul.hpp"
#include "Hardware/NeuralProcessingUnit/Intel/IntelNpuExecutor.hpp"
#include "Hardware/NeuralProcessingUnit/KeptMatrixUnit.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware {

// An Intel NPU as the system's INeuralProcessingUnit: multiplications of 8-bit matrices run on its tiles, with a program the compiler in Intel/Compiler makes for
// each. That is for Meteor Lake, Arrow Lake and Lunar Lake; on later ones start() says so and the CPU does everything. Should the NPU fail, it is left alone from
// then on and computes_in_hardware() becomes false. One caller at a time, except matrix_sums().
class IntelNpuAccelerator final : public KeptMatrixUnit {
 public:
  IntelNpuAccelerator(ICentralProcessingUnit& cpu, scheduling::ICPUScheduler& scheduler, IntelNpuExecutor& executor, allocators::IAllocator& allocator)
      : KeptMatrixUnit(cpu, scheduler, allocator), executor_(executor), matrices_(allocator) {}
  ~IntelNpuAccelerator();

  // Multiplies two matrices on the NPU to see that the results are right. False if they are not, or it could not be done: problem() says what went wrong.
  bool start();
  // Gives everything back to the memory and leaves the NPU alone.
  void stop();
  const char* problem() const { return problem_; }
  // How the run that failed ended, and the firmware's word on it. Ok if none did.
  const IntelNpuExecutor::Result& failed_run() const { return failed_; }
  IntelNpuExecutor& executor() { return executor_; }

  const char* name() const override { return works_ ? "Intel NPU" : "Intel NPU (not in use, computation on the CPU)"; }
  uint32_t compute_units() const override { return works_ ? tiles_ : SoftwareNeuralProcessingUnit::compute_units(); }
  uint64_t busy_us() const override { return SoftwareNeuralProcessingUnit::busy_us() + executor_.busy_us(); }

  MatrixId keep_matrix(ArrayView<const int8_t> a, uint32_t rows, uint32_t columns) override;
  void drop_matrix(MatrixId matrix) override;
  bool multiply_matrix(MatrixId matrix, ArrayView<const int8_t> vectors, uint32_t count) override;
  bool matrix_sums(uint32_t row, ArrayView<int32_t> out) const override;

 private:
  struct Matrix {
    MatrixId id = 0;
    uint32_t rows = 0, columns = 0;
    IntelNpuExecutor::Buffer weights;
  };
  const Matrix* find(MatrixId matrix) const;
  vpu::MatmulShape shape(uint32_t rows, uint32_t columns, uint32_t vectors) const;
  void give_up(const char* problem, const IntelNpuExecutor::Result& run);
  bool grow(IntelNpuExecutor::Buffer* buffer, uint64_t bytes, IntelNpuExecutor::Space space, bool writable);

  IntelNpuExecutor& executor_;
  List<Matrix> matrices_;
  MatrixId next_id_ = 1;
  IntelNpuExecutor::Buffer tables_, program_, inputs_, results_;
  vpu::Generation generation_ = vpu::Generation::V37xx;
  uint32_t tiles_ = 0;
  vpu::MatmulShape last_;  // whose sums are in results_
  uint32_t last_rows_ = 0;
  IntelNpuExecutor::Result failed_{IntelNpuExecutor::Status::Ok, 0, 0};
  const char* problem_ = "";
};

const char* intel_npu_run_status_name(IntelNpuExecutor::Status status);

}  // namespace hardware
