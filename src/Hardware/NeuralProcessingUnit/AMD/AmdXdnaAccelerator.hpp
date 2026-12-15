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
#include "Hardware/NeuralProcessingUnit/AMD/AmdXdnaExecutor.hpp"
#include "Hardware/NeuralProcessingUnit/AMD/Compiler/AieMatmulArray.hpp"
#include "Hardware/NeuralProcessingUnit/Software/SoftwareNeuralProcessingUnit.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware {

// An XDNA 2 NPU as the system's INeuralProcessingUnit: multiplications of 8-bit matrices run on its tile array, with programs the compiler in AMD/Compiler
// makes. Small ones, and everything in floating point, are done by the CPU as before. Should the NPU fail, it is left alone from then on and
// computes_in_hardware() becomes false; matmul_i8 goes on with the CPU. One caller at a time, except matrix_sums().
class AmdXdnaAccelerator final : public SoftwareNeuralProcessingUnit {
 public:
  // Products with fewer multiplications than this are quicker on the CPU than the way to the NPU and back.
  static constexpr uint64_t kSmallest = 4u << 20;

  AmdXdnaAccelerator(ICentralProcessingUnit& cpu, scheduling::ICPUScheduler& scheduler, AmdXdnaExecutor& executor, allocators::IAllocator& allocator);
  ~AmdXdnaAccelerator();

  // Compiles the programs, gives them to the firmware and multiplies two matrices to see that the results are right. False if any of it fails.
  [[nodiscard]] bool start();
  // Why start() failed or the NPU was given up: AmdXdnaError::None with "wrong result" when the arithmetic was wrong.
  AmdXdnaError error() const { return error_; }
  const char* problem() const { return problem_; }

  const char* name() const override { return works_ ? "AMD XDNA 2 NPU" : "AMD XDNA 2 NPU (software path)"; }
  bool computes_in_hardware() const override { return works_; }
  uint32_t compute_units() const override { return works_ ? aie::kLanes : SoftwareNeuralProcessingUnit::compute_units(); }
  uint64_t busy_us() const override { return SoftwareNeuralProcessingUnit::busy_us() + executor_.busy_us(); }

  bool matmul_i8(ArrayView<const int8_t> a, ArrayView<const int8_t> b, ArrayView<int32_t> c, uint32_t m, uint32_t n, uint32_t k) override;
  MatrixId keep_matrix(ArrayView<const int8_t> a, uint32_t rows, uint32_t columns) override;
  void drop_matrix(MatrixId matrix) override;
  bool multiply_matrix(MatrixId matrix, ArrayView<const int8_t> vectors, uint32_t count) override;
  bool matrix_sums(uint32_t row, ArrayView<int32_t> out) const override;

 private:
  // The array set-ups, smallest first: for up to 8 vectors and for up to 64.
  static constexpr uint32_t kPrograms = 2;
  static constexpr aie::MatmulKernel kKernels[kPrograms] = {{8}, {64}};
  struct Matrix {
    MatrixId id = 0;
    uint32_t rows = 0, columns = 0;
    ArrayView<uint8_t> data;
  };
  Matrix* find(MatrixId matrix);
  void give_up(AmdXdnaError error, const char* problem);
  bool grow(ArrayView<uint8_t>* view, uint64_t size);
  bool self_test(bool* wrong);

  AmdXdnaExecutor& executor_;
  allocators::IAllocator& allocator_;
  List<Matrix> matrices_;
  MatrixId next_id_ = 1;
  ByteBuffer instructions_;
  ArrayView<uint8_t> inputs_, results_;
  aie::MatmulRun last_;            // whose sums are in results_
  uint32_t last_rows_ = 0, last_count_ = 0;
  AmdXdnaError error_ = AmdXdnaError::None;
  const char* problem_ = "";
  bool works_ = false;
};

}  // namespace hardware
