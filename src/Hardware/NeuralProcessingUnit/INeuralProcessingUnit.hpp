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
#include "Utility/ArrayView.hpp"
#include "Hardware/Clock/IClock.hpp"
#include "Hardware/IHardware.hpp"

namespace hardware {

enum class NpuActivation : uint8_t { Relu, Sigmoid, Tanh };

// A neural / tensor accelerator: the primitives neural-network inference is
// built from. Matrices are dense row-major. Implementations live in subfolders:
// a CPU one that works anywhere, and per-vendor classes for hardware NPUs.
class INeuralProcessingUnit : public IHardware {
 public:
  virtual uint32_t compute_units() const = 0;  // independent execution units
  virtual uint64_t memory_bytes() const = 0;   // dedicated on-device memory (0 = shares system RAM)
  // Whether large multiplications of 8-bit matrices (matmul_i8 and the kept matrices below) run on a neural unit of the machine's own. False where the CPU's
  // cores do them, because there is no such unit, its firmware is not running, or this tree has no compiler for it (Intel's): a caller that has a better way
  // to use those (or a GPU) should take it. May become false when the unit fails. Where it is true the unit keeps matrices.
  virtual bool computes_in_hardware() const { return false; }
  // The clock the unit times its work with (nullptr: it does not). It must outlive the unit.
  virtual void set_clock(const IClock* /*clock*/) {}
  // Microseconds the unit has spent computing since it started (cumulative; 0 if it does not measure). The change over an interval, divided by the
  // interval, is how busy it was: this is what the computer manager's NPU meter shows.
  virtual uint64_t busy_us() const { return 0; }

  // C[m x n] = A[m x k] * B[k x n]. Quantized inference: 8-bit inputs, 32-bit
  // accumulators (no overflow for k up to 2^17). Each matrix is a view that must
  // hold at least its m*k, k*n or m*n elements; a smaller one is refused (false)
  // instead of being overrun.
  virtual bool matmul_i8(ArrayView<const int8_t> a, ArrayView<const int8_t> b, ArrayView<int32_t> c, uint32_t m,
                         uint32_t n, uint32_t k) = 0;
  // The same in 32-bit floating point.
  virtual bool matmul_f32(ArrayView<const float> a, ArrayView<const float> b, ArrayView<float> c, uint32_t m,
                          uint32_t n, uint32_t k) = 0;

  // A matrix the unit keeps in its own form, to multiply many vectors by, as a neural network does with its weights. It is cut into strips of
  // kStripColumns columns (the last may be narrower), and the sums of each strip are given separately, so that each can have its own scale.
  //
  // keep_matrix() copies `a` [rows x columns] and returns its number, or 0 if the unit cannot keep it (the default): use matmul_i8 then.
  using MatrixId = uint32_t;
  static constexpr uint32_t kStripColumns = 256;
  static constexpr uint32_t kMostVectors = 64;
  virtual MatrixId keep_matrix(ArrayView<const int8_t> /*a*/, uint32_t /*rows*/, uint32_t /*columns*/) { return 0; }
  virtual void drop_matrix(MatrixId /*matrix*/) {}
  // Multiplies a kept matrix by `count` vectors (up to kMostVectors), one after another in `vectors` (count x columns). False if it failed; nothing is lost
  // but the result. The sums are read with matrix_sums() until the next multiplication, also from several threads at once: for row `row`, `out` gets the sum
  // of each strip for each vector, [strips x count].
  virtual bool multiply_matrix(MatrixId /*matrix*/, ArrayView<const int8_t> /*vectors*/, uint32_t /*count*/) { return false; }
  virtual bool matrix_sums(uint32_t /*row*/, ArrayView<int32_t> /*out*/) const { return false; }

  // Element-wise, in place, over the whole view.
  virtual bool activate(ArrayView<float> data, NpuActivation kind) = 0;
  // Softmax over the whole view, in place (numerically stable).
  virtual bool softmax(ArrayView<float> data) = 0;

 protected:
  constexpr INeuralProcessingUnit() = default;
  ~INeuralProcessingUnit() = default;
};

}  // namespace hardware
