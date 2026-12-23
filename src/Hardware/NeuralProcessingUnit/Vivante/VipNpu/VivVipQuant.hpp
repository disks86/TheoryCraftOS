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

// Requantisation parameters of the NN core (VipNpu.md 11.3), computed on IEEE-754 single-precision bit patterns with emulation::softfloat:
// the AArch64 kernel has no floating-point registers, so no float appears in this unit's code.
//
//   scale = in_scale x weight_scale / out_scale      (each step rounded to nearest even, as single precision)
//   e     = bits 30:23 of scale
//   NN v7:                      shift = (126 - e) + 16, multiplier = bits 22:8  (15 bits)
//   NN v8:                      shift = (126 - e) + 1,  multiplier = bits 22:0  (23 bits)
//   NN v8 with NN_FLOAT_POST_MULT: shift = e & 0x7F,    multiplier = bits 22:0
//
// The shift field is 7 bits wide; a scale whose shift does not fit, or a scale that is not a positive normal number, is refused.
#pragma once
#include <stdint.h>

namespace hardware::viv_vip {

struct VivVipRequant {
  uint32_t multiplier = 0;   // what goes into the four post_multiplier fields
  uint32_t shift = 0;        // what goes into post_shift and post_shift_bit_5_6
};

enum class RequantError : uint8_t {
  None,
  BadScale,      // zero, negative, denormal, infinite or NaN
  ShiftRange,    // the shift would not fit 7 bits (the scale is too large or too small for the core)
  BadVersion,    // an NN version other than 7 or 8
};
const char* requant_error_name(RequantError error);

// in_scale x weight_scale / out_scale as a single-precision bit pattern (0 when an operand is not a positive normal number or the result
// is not one).
uint32_t combined_scale_bits(uint32_t in_scale_bits, uint32_t weight_scale_bits, uint32_t out_scale_bits);

// The descriptor values for a scale (11.3).
[[nodiscard]] RequantError requantisation(uint32_t scale_bits, uint32_t nn_version, bool float_post_mult, VivVipRequant* out);

// True for a positive, normal, finite single.
constexpr bool positive_normal(uint32_t bits) {
  const uint32_t exponent = (bits >> 23) & 0xFF;
  return (bits >> 31) == 0 && exponent != 0 && exponent != 0xFF;
}

}  // namespace hardware::viv_vip
