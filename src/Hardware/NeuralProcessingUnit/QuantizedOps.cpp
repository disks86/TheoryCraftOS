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

#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"

namespace hardware::quantized {

bool split_scale(uint32_t bits, Scale* out) {
  const uint32_t exponent = (bits >> 23) & 0xFF;
  uint32_t mantissa = bits & 0x7FFFFF;
  if ((bits >> 31) != 0 || exponent == 0xFF || (exponent == 0 && mantissa == 0)) return false;
  int32_t e = static_cast<int32_t>(exponent) - 150;   // value = 1.m * 2^(E-127) = (2^23 + m) * 2^(E-150)
  if (exponent == 0) {
    // A denormal: m * 2^-149. Normalise so the mantissa has its top bit at 2^23.
    const int32_t up = __builtin_clz(mantissa) - 8;
    mantissa <<= up;
    e = -149 - up;
  } else {
    mantissa |= 0x800000;
  }
  out->mantissa = mantissa;
  out->exponent = e;
  return true;
}

namespace {
// floor(numerator * 2^bits / denominator) and whether there was a remainder, by long division one bit at a time. numerator < denominator * 2 is NOT
// required; the quotient must fit 64 bits (the callers arrange that), and denominator < 2^63.
struct Quotient {
  uint64_t value;
  bool inexact;
  bool half_or_more;   // the remainder is at least half the denominator (for rounding to nearest)
};
Quotient divide_shifted(uint64_t numerator, uint32_t bits, uint64_t denominator) {
  uint64_t quotient = numerator / denominator;
  uint64_t remainder = numerator % denominator;
  for (uint32_t i = 0; i < bits; ++i) {
    remainder <<= 1;
    const uint64_t take = remainder >= denominator;
    remainder -= denominator & (0 - take);
    quotient = (quotient << 1) | take;
  }
  return Quotient{quotient, remainder != 0, remainder >= denominator - remainder};
}

// numerator / denominator (both non-zero, numerator < 2^48, denominator < 2^32) as a multiplier in [2^30, 2^31) and the exponent of the quotient:
// numerator / denominator ~= multiplier * 2^exponent.
void normalised_quotient(uint64_t numerator, uint64_t denominator, uint32_t* multiplier, int32_t* exponent) {
  // Bring the quotient to 2^31 <= q < 2^33, then round to 31 bits.
  const int32_t numerator_top = 63 - __builtin_clzll(numerator);
  const int32_t denominator_top = 63 - __builtin_clzll(denominator);
  // numerator * 2^s / denominator lies in [2^(nt - dt + s - 1), 2^(nt - dt + s + 1)); want the lower bound 2^31.
  const int32_t s = 32 - (numerator_top - denominator_top);   // 32 - 47 .. 32 + 31
  Quotient q;
  if (s >= 0) {
    q = divide_shifted(numerator, static_cast<uint32_t>(s), denominator);
  } else {
    // (only when the numerator is far larger: shift the denominator instead; nt - dt > 32 means dt < 16, so the shifted denominator fits)
    q = divide_shifted(numerator, 0, denominator << static_cast<uint32_t>(-s));
  }
  // q.value in [2^31, 2^33): reduce to 31 significant bits, rounding to nearest (ties upward: they do not occur with a sticky remainder below).
  int32_t e = -s;
  uint64_t value = q.value;
  bool sticky = q.inexact;
  while (value >= (uint64_t{1} << 32)) {
    sticky |= (value & 1) != 0;
    value >>= 1;
    ++e;
  }
  // value in [2^31, 2^32): one more bit to drop.
  uint64_t rounded = (value >> 1) + (value & 1);
  ++e;
  (void)sticky;
  if (rounded == (uint64_t{1} << 31)) {
    rounded >>= 1;
    ++e;
  }
  *multiplier = static_cast<uint32_t>(rounded);
  *exponent = e;
}
}  // namespace

uint32_t float32_bits_of_ratio(uint32_t numerator, uint32_t denominator) {
  if (numerator == 0 || denominator == 0) return 0;
  // A quotient with 24 significant bits plus guard information: q in [2^25, 2^27).
  const int32_t nt = 31 - __builtin_clz(numerator), dt = 31 - __builtin_clz(denominator);
  const int32_t s = 26 - (nt - dt);   // >= -5
  Quotient q = s >= 0 ? divide_shifted(numerator, static_cast<uint32_t>(s), denominator) : divide_shifted(numerator, 0, uint64_t{denominator} << static_cast<uint32_t>(-s));
  int32_t e = -s;
  uint64_t value = q.value;
  bool sticky = q.inexact;
  // Reduce to exactly 24 bits with round-to-nearest-even.
  uint32_t drop = static_cast<uint32_t>(63 - __builtin_clzll(value)) - 23;   // 2 or 3
  const uint64_t dropped = value & ((uint64_t{1} << drop) - 1);
  const uint64_t half = uint64_t{1} << (drop - 1);
  value >>= drop;
  e += static_cast<int32_t>(drop);
  const bool up = dropped > half || (dropped == half && (sticky || (value & 1) != 0));
  value += up;
  if (value == (uint64_t{1} << 24)) {
    value >>= 1;
    ++e;
  }
  // value * 2^e with value in [2^23, 2^24): biased exponent = e + 150.
  return (static_cast<uint32_t>(e + 150) << 23) | (static_cast<uint32_t>(value) & 0x7FFFFF);
}

uint32_t average_pool_weight_scale_bits(uint32_t kernel_width, uint32_t kernel_height) {
  const uint64_t area = uint64_t{kernel_width} * kernel_height * 16;
  if (area == 0 || area > 0xFFFFFFFFu) return 0;
  return float32_bits_of_ratio(1, static_cast<uint32_t>(area));
}

int64_t FixedMultiplier::apply(int64_t value) const {
  if (value == 0 || multiplier == 0) return 0;
  const bool negative = value < 0;
  const uint64_t magnitude = negative ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value);
  uint64_t result;
  if (shift <= 0) {
    // A left shift: saturate when it leaves 63 bits.
    const uint32_t left = static_cast<uint32_t>(-shift);
    uint64_t product;
    if (__builtin_mul_overflow(magnitude, uint64_t{multiplier}, &product) || left >= 63 || (product >> (63 - left)) != 0) {
      result = static_cast<uint64_t>(INT64_MAX);
    } else {
      result = product << left;
    }
  } else if (magnitude < (uint64_t{1} << 32)) {
    if (shift > 64) return 0;
    const uint64_t product = magnitude * multiplier;   // < 2^63
    if (shift == 64) return 0;                          // (below a half: product < 2^63)
    result = (product + (uint64_t{1} << (shift - 1))) >> shift;
  } else {
    // A wide value: multiply in two halves (hi * m * 2^32 + lo * m), keeping 96 bits.
    const uint64_t low = (magnitude & 0xFFFFFFFFu) * multiplier;
    const uint64_t high = (magnitude >> 32) * multiplier + (low >> 32);   // bits 32..95 of the product
    const uint64_t low32 = low & 0xFFFFFFFFu;
    if (shift > 96) return 0;
    if (shift <= 32) {
      const uint64_t rounding = uint64_t{1} << (shift - 1);
      const uint64_t low_part = low32 + rounding;   // < 2^33
      const uint64_t carried = high + (low_part >> 32);
      if ((carried >> (31 + shift)) != 0) {
        result = static_cast<uint64_t>(INT64_MAX);
      } else {
        result = (carried << (32 - shift)) | ((low_part & 0xFFFFFFFFu) >> shift);
        if (shift == 32) result = carried;
      }
    } else {
      const uint32_t s = static_cast<uint32_t>(shift - 32);   // 1..64
      if (s == 64) {
        result = high >> 63;   // the rounding bit alone
      } else {
        result = (high >> s) + ((high >> (s - 1)) & 1);
      }
    }
  }
  if (result > static_cast<uint64_t>(INT64_MAX)) result = static_cast<uint64_t>(INT64_MAX);
  return negative ? -static_cast<int64_t>(result) : static_cast<int64_t>(result);
}

bool multiplier_of_product_ratio(uint32_t a_bits, uint32_t b_bits, uint32_t c_bits, FixedMultiplier* out) {
  Scale a, b, c;
  if (!split_scale(a_bits, &a) || !split_scale(b_bits, &b) || !split_scale(c_bits, &c)) [[unlikely]] return false;
  uint32_t multiplier = 0;
  int32_t exponent = 0;
  normalised_quotient(uint64_t{a.mantissa} * b.mantissa, c.mantissa, &multiplier, &exponent);
  out->multiplier = multiplier;
  out->shift = -(exponent + a.exponent + b.exponent - c.exponent);
  return true;
}

bool multiplier_of_ratio(uint32_t a_bits, uint32_t b_bits, FixedMultiplier* out) {
  Scale a, b;
  if (!split_scale(a_bits, &a) || !split_scale(b_bits, &b)) [[unlikely]] return false;
  uint32_t multiplier = 0;
  int32_t exponent = 0;
  normalised_quotient(a.mantissa, b.mantissa, &multiplier, &exponent);
  out->multiplier = multiplier;
  out->shift = -(exponent + a.exponent - b.exponent);
  return true;
}

namespace {
constexpr uint32_t kMostDimension = 65535;

bool output_dimension_ok(uint32_t input, uint32_t pad_before, uint32_t pad_after, uint32_t kernel, uint32_t stride, uint32_t output) {
  const uint64_t padded = uint64_t{input} + pad_before + pad_after;
  return padded >= kernel && (padded - kernel) / stride + 1 == output;
}

uint8_t saturate_u8(int64_t value) {
  value = value < 0 ? 0 : value;
  return static_cast<uint8_t>(value > 255 ? 255 : value);
}
}  // namespace

bool convolution_valid(const NpuConvolution& c) {
  const uint32_t sizes[] = {c.input_height, c.input_width, c.input_channels, c.output_height, c.output_width, c.output_channels, c.kernel_height, c.kernel_width, c.stride_y, c.stride_x};
  for (const uint32_t size : sizes)
    if (size == 0 || size > kMostDimension) [[unlikely]] return false;
  if (c.pad_top >= c.kernel_height || c.pad_bottom >= c.kernel_height || c.pad_left >= c.kernel_width || c.pad_right >= c.kernel_width) [[unlikely]] return false;
  if (!output_dimension_ok(c.input_height, c.pad_top, c.pad_bottom, c.kernel_height, c.stride_y, c.output_height) ||
      !output_dimension_ok(c.input_width, c.pad_left, c.pad_right, c.kernel_width, c.stride_x, c.output_width)) [[unlikely]] {
    return false;
  }
  if (!scale_usable(c.input.scale_bits) || !scale_usable(c.output.scale_bits)) [[unlikely]] return false;
  const uint64_t in_bytes = uint64_t{c.input_height} * c.input_width * c.input_channels;
  const uint64_t out_bytes = uint64_t{c.output_height} * c.output_width * c.output_channels;
  if (in_bytes > 0xFFFFFFFFu || out_bytes > 0xFFFFFFFFu) [[unlikely]] return false;
  const uint64_t window = uint64_t{c.kernel_height} * c.kernel_width;
  if (c.kind == NpuConvolutionKind::AveragePool) {
    return c.output_channels == c.input_channels && c.weights.empty() && c.bias.empty() && window * 16 <= 0xFFFFFFFFu;
  }
  if (!scale_usable(c.weights_quantization.scale_bits)) [[unlikely]] return false;
  uint64_t weights = window * c.input_channels;
  if (c.kind == NpuConvolutionKind::Depthwise) {
    if (c.output_channels != c.input_channels) [[unlikely]] return false;
  } else {
    weights *= c.output_channels;   // (below 2^64: four 16-bit factors)
  }
  // The sum must fit 32 bits before the bias: window * input channels products of at most 255 * 255.
  const uint64_t terms = window * (c.kind == NpuConvolutionKind::Depthwise ? 1 : c.input_channels);
  if (terms > (uint64_t{1} << 15)) [[unlikely]] return false;   // 2^15 * 255 * 255 < 2^31
  if (weights > 0xFFFFFFFFu || c.weights.size() < weights) [[unlikely]] return false;
  return c.bias.empty() || c.bias.size() >= c.output_channels;
}

uint64_t input_bytes(const NpuConvolution& c) { return convolution_valid(c) ? uint64_t{c.input_height} * c.input_width * c.input_channels : 0; }
uint64_t output_bytes(const NpuConvolution& c) { return convolution_valid(c) ? uint64_t{c.output_height} * c.output_width * c.output_channels : 0; }
uint64_t weight_bytes(const NpuConvolution& c) {
  if (!convolution_valid(c) || c.kind == NpuConvolutionKind::AveragePool) return 0;
  const uint64_t per_filter = uint64_t{c.kernel_height} * c.kernel_width * c.input_channels;
  return c.kind == NpuConvolutionKind::Depthwise ? per_filter : per_filter * c.output_channels;
}

bool convolve(const NpuConvolution& c, ArrayView<const uint8_t> input, ArrayView<uint8_t> output) {
  if (!convolution_valid(c)) [[unlikely]] return false;
  const uint64_t in_bytes = uint64_t{c.input_height} * c.input_width * c.input_channels;
  const uint64_t out_bytes = uint64_t{c.output_height} * c.output_width * c.output_channels;
  if (input.size() < in_bytes || output.size() < out_bytes) [[unlikely]] return false;
  const bool pool = c.kind == NpuConvolutionKind::AveragePool;
  const bool depthwise = c.kind != NpuConvolutionKind::Standard;
  const uint32_t weight_scale = pool ? average_pool_weight_scale_bits(c.kernel_width, c.kernel_height) : c.weights_quantization.scale_bits;
  const int32_t weight_zero = pool ? kAveragePoolWeightZeroPoint : c.weights_quantization.zero_point;
  FixedMultiplier scale;
  if (!multiplier_of_product_ratio(c.input.scale_bits, weight_scale, c.output.scale_bits, &scale)) [[unlikely]] return false;
  const int32_t input_zero = c.input.zero_point;
  const uint64_t filter_step = uint64_t{c.kernel_height} * c.kernel_width * c.input_channels;   // one Standard filter
  for (uint32_t oy = 0; oy < c.output_height; ++oy) {
    for (uint32_t ox = 0; ox < c.output_width; ++ox) {
      const ArrayView<uint8_t> out_pixel = output.subview((uint64_t{oy} * c.output_width + ox) * c.output_channels, c.output_channels);
      // The rows and columns of the window that lie inside the input (padding reads the zero point, which contributes nothing).
      const int64_t top = int64_t{oy} * c.stride_y - c.pad_top, left = int64_t{ox} * c.stride_x - c.pad_left;
      const uint32_t ky_begin = top < 0 ? static_cast<uint32_t>(-top) : 0, kx_begin = left < 0 ? static_cast<uint32_t>(-left) : 0;
      const int64_t rows_left = int64_t{c.input_height} - top, columns_left = int64_t{c.input_width} - left;
      const uint32_t ky_end = rows_left < int64_t{c.kernel_height} ? static_cast<uint32_t>(rows_left) : c.kernel_height;
      const uint32_t kx_end = columns_left < int64_t{c.kernel_width} ? static_cast<uint32_t>(columns_left) : c.kernel_width;
      for (uint32_t oc = 0; oc < c.output_channels; ++oc) {
        int64_t sum = c.bias.empty() ? 0 : c.bias[oc];
        for (uint32_t ky = ky_begin; ky < ky_end; ++ky) {
          for (uint32_t kx = kx_begin; kx < kx_end; ++kx) {
            const uint64_t in_at = (static_cast<uint64_t>(top + ky) * c.input_width + static_cast<uint64_t>(left + kx)) * c.input_channels;
            const uint64_t tap = (uint64_t{ky} * c.kernel_width + kx) * c.input_channels;
            if (pool) {
              sum += (int32_t{input[in_at + oc]} - input_zero) * (int32_t{kAveragePoolWeight} - weight_zero);
            } else if (depthwise) {
              sum += (int32_t{input[in_at + oc]} - input_zero) * (int32_t{c.weights[tap + oc]} - weight_zero);
            } else {
              const ArrayView<const uint8_t> in_taps = input.subview(in_at, c.input_channels);
              const ArrayView<const uint8_t> weights = c.weights.subview(oc * filter_step + tap, c.input_channels);
              int32_t partial = 0;
              for (uint32_t ic = 0; ic < c.input_channels; ++ic) partial += (int32_t{in_taps[ic]} - input_zero) * (int32_t{weights[ic]} - weight_zero);
              sum += partial;
            }
          }
        }
        out_pixel[oc] = saturate_u8(scale.apply(sum) + c.output.zero_point);
      }
    }
  }
  return true;
}

bool add(ArrayView<const uint8_t> a, NpuQuantization qa, ArrayView<const uint8_t> b, NpuQuantization qb, ArrayView<uint8_t> out, NpuQuantization qout) {
  FixedMultiplier scale_a, scale_b;
  if (a.size() < out.size() || b.size() < out.size() || !multiplier_of_ratio(qa.scale_bits, qout.scale_bits, &scale_a) ||
      !multiplier_of_ratio(qb.scale_bits, qout.scale_bits, &scale_b)) [[unlikely]] {
    return false;
  }
  constexpr uint32_t kGuardBits = 20;
  for (uint64_t i = 0; i < out.size(); ++i) {
    // (each term is clamped far outside the output range, so that the sum of two saturated terms cannot wrap)
    constexpr int64_t kFar = int64_t{1} << 50;
    int64_t term_a = scale_a.apply((int64_t{a[i]} - qa.zero_point) * (int64_t{1} << kGuardBits));
    int64_t term_b = scale_b.apply((int64_t{b[i]} - qb.zero_point) * (int64_t{1} << kGuardBits));
    term_a = term_a > kFar ? kFar : (term_a < -kFar ? -kFar : term_a);
    term_b = term_b > kFar ? kFar : (term_b < -kFar ? -kFar : term_b);
    const int64_t wide = term_a + term_b;
    // Back by the guard bits, halves away from zero.
    const int64_t magnitude = wide < 0 ? -wide : wide;
    const int64_t rounded = (magnitude + (int64_t{1} << (kGuardBits - 1))) >> kGuardBits;
    out[i] = saturate_u8((wide < 0 ? -rounded : rounded) + qout.zero_point);
  }
  return true;
}

}  // namespace hardware::quantized
