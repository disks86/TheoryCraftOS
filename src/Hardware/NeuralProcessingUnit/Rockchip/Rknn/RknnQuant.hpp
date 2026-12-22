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

// Requantization values for the RKNN data processing unit (docs/Hardware/Rockchip/RknnNpu.md 11.4 and 11.7): from the scales of the tensors to the
// multiplier, shift and offset fields of the DPU registers. Scales are bit patterns of IEEE-754 singles; float32 arithmetic is done with
// emulation::softfloat in the order the document gives, so the fields are bit-for-bit what a float32 computation gives, and no floating-point register is
// used. Every function checks the width of the fields it produces and answers an error instead of a value that would wrap.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/INeuralProcessingUnit.hpp"

namespace hardware::rknn {

enum class QuantError : uint8_t {
  None,
  BadScale,        // a scale that is zero, negative, infinite or not a number (or a ratio of scales that left the range of a single)
  ShiftOutOfRange, // the scales are too far apart for the shift field
};
const char* quant_error_name(QuantError error);

// CORE_CLIP_TRUNCATE from the weight scale alone: 1 for the scales of the document's list, else 0.
uint32_t truncate_bits_for_weight_scale(uint32_t weight_scale_bits);
// The document's second rule: raised while (bias - correction + 255 * 255 * kernel_width * kernel_height) / 2^bits, for the largest and the smallest
// (bias - correction) of any output channel, needs more than 32 bits by the estimate ceil(log2(|m|)) + 1. At most 31 (the field has 5 bits).
uint32_t raise_truncate_bits(uint32_t bits, int64_t smallest_bias, int64_t largest_bias, uint32_t kernel_width, uint32_t kernel_height);

// DPU_OUT_CVT_SCALE / _SHIFT / _OFFSET of a convolution.
struct OutputScale {
  uint32_t scale = 0;    // OUT_CVT_SCALE, 0x4000..0x8000
  uint32_t shift = 0;    // OUT_CVT_SHIFT, 0..4095: the right shift the DPU applies
  uint32_t offset = 0;   // OUT_CVT_OFFSET: output zero point - 0x80, two's complement
};
// ratio = input scale * weight scale / output scale. `truncate_bits` is what CORE_CLIP_TRUNCATE already took off the sum (the document takes 1 off the
// shift for a truncation of 1; this takes off the truncation, which is the same for 0 and 1 and keeps the arithmetic right above that).
[[nodiscard]] QuantError convolution_output_scale(uint32_t input_scale_bits, uint32_t weight_scale_bits, NpuQuantization output, uint32_t truncate_bits, OutputScale* out);

// DPU_EW_CVT_SCALE_VALUE and DPU_EW_CVT_OFFSET_VALUE for the tensor added to a convolution's result: ratio = addend scale / (input scale * weight scale).
struct AddendScale {
  uint32_t scale = 0;    // EW_OP_CVT_SCALE, 0x4000..0x7FFF
  uint32_t shift = 0;    // EW_OP_CVT_SHIFT, 0..63
  uint32_t offset = 0;   // EW_OP_CVT_OFFSET: 0x80 - addend zero point
};
[[nodiscard]] QuantError fused_addend_scale(uint32_t input_scale_bits, uint32_t weight_scale_bits, NpuQuantization addend, AddendScale* out);

// 11.7 to_fixed: (f, e) = frexp(ratio), scale = round(f * 32768), shift = 15 - e; 32768 becomes 16384 with one shift less.
struct FixedScale {
  uint32_t scale = 0;   // 16384..32767
  int32_t shift = 0;
};
[[nodiscard]] QuantError to_fixed(uint32_t ratio_bits, FixedScale* out);

// Every field of a stand-alone addition: each input is brought to the larger of the two input scales, times 2^14; the sum goes to the output scale.
struct AdditionScales {
  uint32_t bs_scale = 0, bs_shift = 0;     // first input: DPU_BS_MUL_CFG operand and shift (0..63), also BS_MUL_SHIFT_VALUE_NEG
  uint32_t bs_offset = 0;                  // DPU_BS_ALU_CFG: 0x80 - first zero point
  uint32_t ew_scale = 0, ew_shift = 0;     // second input: EW_OP_CVT_SCALE and EW_OP_CVT_SHIFT (0..63)
  uint32_t ew_offset = 0;                  // DPU_EW_CVT_OFFSET_VALUE: 0x80 - second zero point
  uint32_t out_scale = 0, out_shift = 0;   // OUT_CVT_SCALE and OUT_CVT_SHIFT (0..4095)
  uint32_t out_offset = 0;                 // OUT_CVT_OFFSET: output zero point - 0x80, two's complement
};
[[nodiscard]] QuantError addition_scales(NpuQuantization first, NpuQuantization second, NpuQuantization output, AdditionScales* out);

}  // namespace hardware::rknn
