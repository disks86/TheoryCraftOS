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

// The CPU reference for the quantized 8-bit operations of INeuralProcessingUnit (convolution, depthwise convolution, average pooling, addition), and the
// helpers on float32 bit patterns that go with them. Integer arithmetic only: no floating-point instruction is used, so this runs in kernels built without
// floating-point registers, and gives the same bytes on every architecture.
//
// Method. A scale is the bit pattern of a positive finite single: mantissa * 2^exponent with a 24-bit mantissa (Scale below). A ratio of scales
// (s1 * s2 / s3, or s1 / s2) is turned into a multiplier in [2^30, 2^31) and a right shift, by an integer long division that rounds the quotient to nearest
// (FixedMultiplier: value ~= multiplier * 2^-shift, relative error at most 2^-31). A 32-bit sum is then scaled as
//     round_half_away_from_zero(sum * multiplier / 2^shift)
// computed exactly in 64 bits (|sum| < 2^31, multiplier < 2^31). The result differs from the exact real-number result only when that lies within
// 2^-31 * |result| of a half, which for 8-bit outputs means exact ties and practically nothing else.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::quantized {

// --- float32 bit patterns

// A positive finite single taken apart: value = mantissa * 2^exponent, 2^23 <= mantissa < 2^24 (denormals are normalised).
struct Scale {
  uint32_t mantissa = 0;
  int32_t exponent = 0;
};
// False for zero, negative numbers, infinities and NaNs.
[[nodiscard]] bool split_scale(uint32_t bits, Scale* out);
inline bool scale_usable(uint32_t bits) {
  Scale ignored;
  return split_scale(bits, &ignored);
}
// The single nearest to numerator / denominator (ties to even), as bits; both above zero, the quotient within the normal range of a single (it is, for
// any two 32-bit integers). 0 if either is zero.
uint32_t float32_bits_of_ratio(uint32_t numerator, uint32_t denominator);
// The weight scale of an average pool done as a depthwise convolution whose every weight is 16 above its zero point: 1 / (kernel_width * kernel_height * 16).
uint32_t average_pool_weight_scale_bits(uint32_t kernel_width, uint32_t kernel_height);
inline constexpr uint8_t kAveragePoolWeightZeroPoint = 128;
inline constexpr uint8_t kAveragePoolWeight = 144;   // every weight: 16 above the zero point

// --- fixed-point multipliers

// value ~= multiplier * 2^-shift, with 2^30 <= multiplier < 2^31. `shift` may be anything from very negative to very positive.
struct FixedMultiplier {
  uint32_t multiplier = 0;
  int32_t shift = 0;
  // round_half_away_from_zero(value * this), saturated to the int64 range (a shift far to the left) and 0 for a shift far to the right.
  int64_t apply(int64_t value) const;
};
// a * b / c and a / b of scales. False if a scale is not usable.
[[nodiscard]] bool multiplier_of_product_ratio(uint32_t a_bits, uint32_t b_bits, uint32_t c_bits, FixedMultiplier* out);
[[nodiscard]] bool multiplier_of_ratio(uint32_t a_bits, uint32_t b_bits, FixedMultiplier* out);

// --- the operations

// Whether the description is one convolve() computes: non-zero sizes, kernel and strides within 1..65535 and sizes within 1..65535 per dimension, pads
// below the kernel size, the output shape exactly (input + pads - kernel) / stride + 1, the channel rule of the kind (Depthwise and AveragePool: output
// channels = input channels), at most 32768 products per output value (so that a sum fits 32 bits), weights and bias views of at least the sizes the kind needs (AveragePool: both empty), usable scales, and tensor sizes that
// do not overflow 2^32 bytes.
[[nodiscard]] bool convolution_valid(const NpuConvolution& convolution);
// Bytes of the input and output tensors (0 for a description that is not valid).
uint64_t input_bytes(const NpuConvolution& convolution);
uint64_t output_bytes(const NpuConvolution& convolution);
uint64_t weight_bytes(const NpuConvolution& convolution);
// One image. False for a description that is not valid or views shorter than the tensors.
[[nodiscard]] bool convolve(const NpuConvolution& convolution, ArrayView<const uint8_t> input, ArrayView<uint8_t> output);
// out[i] = saturate(zp_out + round((s_a (a[i] - zp_a) + s_b (b[i] - zp_b)) / s_out)) for every i of `out`. Each input is brought to the output scale with
// a FixedMultiplier applied to its difference shifted left by 20 bits, the two are added, and the sum is rounded once (half away from zero) back by 20
// bits: the error against the real-number result is below 2^-19 of an output step, so only (near) exact ties can differ.
// False if `a` or `b` is shorter than `out` or a scale is not usable.
[[nodiscard]] bool add(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb, ArrayView<uint8_t> out, NpuQuantization qout);

}  // namespace hardware::quantized
