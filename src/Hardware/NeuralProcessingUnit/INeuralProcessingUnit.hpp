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

// How an 8-bit tensor stands for real numbers: real = scale * (value - zero_point). The scale is the bit pattern of an IEEE-754 single, not a float: the
// kernel is built without floating-point registers on some architectures, so no float crosses this part of the interface by value. It must be finite and
// above zero.
struct NpuQuantization {
  uint32_t scale_bits = 0x3F800000;   // 1.0
  uint8_t zero_point = 0;
};

enum class NpuConvolutionKind : uint8_t {
  Standard,      // every output channel sees every input channel
  Depthwise,     // one filter per channel, channel multiplier 1 (output channels = input channels)
  AveragePool,   // the mean over the window, per channel; no weights and no bias
};

// A 2D convolution over 8-bit tensors in NHWC order (one image: rows, columns, channels; the byte of (row, column, channel) is at
// (row * width + column) * channels + channel), with one scale and zero point per tensor (no per-channel scales, no dilation).
// The output shape must be exactly (input + pads - kernel) / stride + 1 in each direction (integer division).
struct NpuConvolution {
  NpuConvolutionKind kind = NpuConvolutionKind::Standard;
  uint32_t input_height = 0, input_width = 0, input_channels = 0;
  uint32_t output_height = 0, output_width = 0, output_channels = 0;
  uint32_t kernel_height = 0, kernel_width = 0;
  uint32_t stride_y = 1, stride_x = 1;
  uint32_t pad_top = 0, pad_bottom = 0, pad_left = 0, pad_right = 0;   // padded positions read as the input's zero point (real 0)
  NpuQuantization input, weights_quantization, output;
  // Standard: [output channel][kernel row][kernel column][input channel]. Depthwise: [kernel row][kernel column][channel]. AveragePool: empty.
  ArrayView<const uint8_t> weights;
  // One per output channel, at the scale input.scale * weights.scale (zero point 0). Empty: all zero.
  ArrayView<const int32_t> bias;
};

// A neural / tensor accelerator: the primitives neural-network inference is
// built from. Matrices are dense row-major. Implementations live in subfolders:
// a CPU one that works anywhere, and per-vendor classes for hardware NPUs.
class INeuralProcessingUnit : public IHardware {
 public:
  virtual uint32_t compute_units() const = 0;  // independent execution units
  virtual uint64_t memory_bytes() const = 0;   // dedicated on-device memory (0 = shares system RAM)
  // Whether large multiplications of 8-bit matrices (matmul_i8 and the kept matrices below) run on a neural unit of the machine's own. False where the CPU's
  // cores do them, because there is no such unit, its firmware is not running, or this tree has no compiler for it: a caller that has a better way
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

  // Quantized 8-bit inference, the form the convolution engines of the SoC NPUs compute in (they produce requantized 8-bit results, not 32-bit sums, so
  // they cannot serve the kept matrices above). The reference for every result is hardware::quantized (QuantizedOps.hpp):
  //   sum = bias + the sum over the window of (input - input zero point) * (weight - weight zero point)
  //   output = saturate to 0..255 (output zero point + sum * input scale * weight scale / output scale, rounded to nearest, halves away from zero)
  // A unit gives exactly that, or a value one step of the output away from it (hardware multipliers are 15 bits wide where the reference's is 31).
  //
  // keep_convolution() checks the description (quantized::convolution_valid), copies the weights and the bias and returns the convolution's number, or 0 if
  // the unit cannot keep it (the default; also when it is out of memory or the description is wrong): the caller then computes it some other way.
  // run_convolution() computes one image: `input` and `output` must hold at least the tensors the description names. False if it failed; nothing is lost but
  // the result. It may be called from several threads at once, also for the same convolution; drop_convolution() must not race with a run of that number.
  using ConvolutionId = uint32_t;
  virtual ConvolutionId keep_convolution(const NpuConvolution& /*convolution*/) { return 0; }
  virtual bool run_convolution(ConvolutionId /*convolution*/, ArrayView<const uint8_t> /*input*/, ArrayView<uint8_t> /*output*/) { return false; }
  virtual void drop_convolution(ConvolutionId /*convolution*/) {}
  // out = a + b, element by element over the whole of `out` (`a` and `b` must be at least as long), each tensor with its own quantization:
  // output = saturate(output zero point + (a scale * (a - a zero point) + b scale * (b - b zero point)) / output scale, rounded to nearest).
  virtual bool add_quantized(ArrayView<const uint8_t> /*a*/, NpuQuantization /*qa*/, ArrayView<const uint8_t> /*b*/, NpuQuantization /*qb*/, ArrayView<uint8_t> /*out*/,
                             NpuQuantization /*qout*/) {
    return false;
  }
  // Whether kept convolutions and additions run on a neural unit of the machine's own (as computes_in_hardware() says for the matrices). May become false
  // when the unit fails.
  virtual bool quantized_in_hardware() const { return false; }
  // For a unit that does only part of this interface in hardware: the unit (the CPU's) it asks for the rest. The system sets it once, before the unit is
  // used; it must outlive this one. A unit that does everything itself ignores it.
  virtual void set_fallback(INeuralProcessingUnit* /*unit*/) {}

  // Element-wise, in place, over the whole view.
  virtual bool activate(ArrayView<float> data, NpuActivation kind) = 0;
  // Softmax over the whole view, in place (numerically stable).
  virtual bool softmax(ArrayView<float> data) = 0;

 protected:
  constexpr INeuralProcessingUnit() = default;
  ~INeuralProcessingUnit() = default;
};

}  // namespace hardware
