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

#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnQuant.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"

namespace hardware::rknn {

namespace {
using emulation::softfloat::Env;
using emulation::softfloat::Format;

// a * b and a / b as float32 operations (round to nearest even). False if the result is not a positive finite number.
bool multiply(uint32_t a, uint32_t b, uint32_t* out) {
  Env env;
  *out = static_cast<uint32_t>(emulation::softfloat::mul(Format::F32, a, b, env));
  return quantized::scale_usable(*out);
}
bool divide(uint32_t a, uint32_t b, uint32_t* out) {
  Env env;
  *out = static_cast<uint32_t>(emulation::softfloat::div(Format::F32, a, b, env));
  return quantized::scale_usable(*out);
}
bool usable(uint32_t a, uint32_t b, uint32_t c) { return quantized::scale_usable(a) && quantized::scale_usable(b) && quantized::scale_usable(c); }
}  // namespace

const char* quant_error_name(QuantError error) {
  static constexpr const char* kNames[] = {"none", "bad scale", "shift out of range"};
  return kNames[static_cast<uint8_t>(error) < 3 ? static_cast<uint8_t>(error) : 0];
}

uint32_t truncate_bits_for_weight_scale(uint32_t weight_scale_bits) {
  // Found by matching the vendor stack on test models (RknnNpu.md 11.4); the rule behind it is not known.
  static constexpr uint32_t kScales[] = {0x3A88323F, 0x3C0060DE, 0x3C06022D, 0x3C1642E3, 0x3C1E3F51, 0x3C5C8AA8, 0x3C615E93, 0x3C7326A2,
                                         0x3C783013, 0x3D1748E6, 0x3D282992, 0x3D2E87AE, 0x3D77F5F6, 0x3A9A5956, 0x3CAEBC56};
  uint32_t found = 0;
  for (const uint32_t scale : kScales) found |= scale == weight_scale_bits;
  return found;
}

uint32_t raise_truncate_bits(uint32_t bits, int64_t smallest_bias, int64_t largest_bias, uint32_t kernel_width, uint32_t kernel_height) {
  const int64_t headroom = int64_t{255} * 255 * kernel_width * kernel_height;
  while (bits < 31) {
    // ceil(log2(|m|)) + 1 > 32 exactly when |m| > 2^31.
    const int64_t low = (smallest_bias + headroom) / (int64_t{1} << bits), high = (largest_bias + headroom) / (int64_t{1} << bits);
    const int64_t limit = int64_t{1} << 31;
    if (low <= limit && low >= -limit && high <= limit && high >= -limit) break;
    ++bits;
  }
  return bits;
}

QuantError convolution_output_scale(uint32_t input_scale_bits, uint32_t weight_scale_bits, NpuQuantization output, uint32_t truncate_bits, OutputScale* out) {
  uint32_t product = 0, ratio = 0;
  if (!usable(input_scale_bits, weight_scale_bits, output.scale_bits) || !multiply(input_scale_bits, weight_scale_bits, &product) || !divide(product, output.scale_bits, &ratio)) [[unlikely]] {
    return QuantError::BadScale;
  }
  // shift = 142 - biased exponent - truncation; the register takes shift - 1.
  const int32_t shift = 142 - static_cast<int32_t>(ratio >> 23) - static_cast<int32_t>(truncate_bits) - 1;
  if (shift < 0 || shift > 4095) [[unlikely]] return QuantError::ShiftOutOfRange;
  uint32_t scale = ((ratio >> 9) & 0x7FFF) + 1;
  scale |= scale < 0x4000 ? 0x4000u : 0u;
  out->scale = scale;
  out->shift = static_cast<uint32_t>(shift);
  out->offset = static_cast<uint32_t>(int32_t{output.zero_point} - 0x80);
  return QuantError::None;
}

QuantError fused_addend_scale(uint32_t input_scale_bits, uint32_t weight_scale_bits, NpuQuantization addend, AddendScale* out) {
  uint32_t product = 0, ratio = 0;
  if (!usable(input_scale_bits, weight_scale_bits, addend.scale_bits) || !multiply(input_scale_bits, weight_scale_bits, &product) || !divide(addend.scale_bits, product, &ratio)) [[unlikely]] {
    return QuantError::BadScale;
  }
  const int32_t shift = 142 - static_cast<int32_t>(ratio >> 23) - 1;
  if (shift < 0 || shift > 63) [[unlikely]] return QuantError::ShiftOutOfRange;
  uint32_t scale = (ratio >> 9) & 0x7FFF;
  scale |= scale < 0x4000 ? 0x4000u : 0u;
  out->scale = scale;
  out->shift = static_cast<uint32_t>(shift);
  out->offset = static_cast<uint32_t>(0x80 - int32_t{addend.zero_point});
  return QuantError::None;
}

QuantError to_fixed(uint32_t ratio_bits, FixedScale* out) {
  quantized::Scale parts;
  if (!quantized::split_scale(ratio_bits, &parts)) [[unlikely]] return QuantError::BadScale;
  // ratio = mantissa * 2^exponent with 2^23 <= mantissa < 2^24, so frexp gives f = mantissa / 2^24 and e = exponent + 24;
  // round(f * 32768) = round(mantissa / 2^9), halves upward (the value is positive).
  uint32_t scale = (parts.mantissa + 256) >> 9;
  int32_t shift = 15 - (parts.exponent + 24);
  if (scale == 32768) {
    scale = 16384;
    shift -= 1;
  }
  out->scale = scale;
  out->shift = shift;
  return QuantError::None;
}

QuantError addition_scales(NpuQuantization first, NpuQuantization second, NpuQuantization output, AdditionScales* out) {
  if (!usable(first.scale_bits, second.scale_bits, output.scale_bits)) [[unlikely]] return QuantError::BadScale;
  // Positive singles order as their bit patterns do.
  const uint32_t larger = first.scale_bits > second.scale_bits ? first.scale_bits : second.scale_bits;
  uint32_t ratio_first = 0, ratio_second = 0, ratio_out = 0;
  if (!divide(first.scale_bits, larger, &ratio_first) || !divide(second.scale_bits, larger, &ratio_second) || !divide(larger, output.scale_bits, &ratio_out)) [[unlikely]] {
    return QuantError::BadScale;
  }
  FixedScale bs, ew, cvt;
  if (to_fixed(ratio_first, &bs) != QuantError::None || to_fixed(ratio_second, &ew) != QuantError::None || to_fixed(ratio_out, &cvt) != QuantError::None) [[unlikely]] {
    return QuantError::BadScale;
  }
  bs.shift -= 14;
  ew.shift -= 14;
  cvt.shift += 14;
  if (bs.shift < 0 || bs.shift > 63 || ew.shift < 0 || ew.shift > 63 || cvt.shift < 0 || cvt.shift > 4095) [[unlikely]] return QuantError::ShiftOutOfRange;
  out->bs_scale = bs.scale;
  out->bs_shift = static_cast<uint32_t>(bs.shift);
  out->bs_offset = static_cast<uint32_t>(0x80 - int32_t{first.zero_point});
  out->ew_scale = ew.scale;
  out->ew_shift = static_cast<uint32_t>(ew.shift);
  out->ew_offset = static_cast<uint32_t>(0x80 - int32_t{second.zero_point});
  out->out_scale = cvt.scale;
  out->out_shift = static_cast<uint32_t>(cvt.shift);
  out->out_offset = static_cast<uint32_t>(int32_t{output.zero_point} - 0x80);
  return QuantError::None;
}

}  // namespace hardware::rknn
