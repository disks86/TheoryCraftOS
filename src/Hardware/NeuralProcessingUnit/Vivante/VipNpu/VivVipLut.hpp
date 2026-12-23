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

// The TP engine's piecewise lookup tables and output scaling (VipNpu.md 11.8): the 21-bit float of the table entries, the ReLU,
// absolute-value and logistic tables, the TP_BFLOAT16 block swap and trailer, and the post multiplier and shift of these operations.
//
// All arithmetic is on IEEE-754 bit patterns through emulation::softfloat (the AArch64 kernel has no floating-point registers); the
// logistic function needs e^-x, computed here in binary64 by range reduction and a Taylor polynomial and then rounded to binary32, which
// is how the host's expf result is formed (correctly rounded in all but rare halfway cases; VivVipLutTest compares every table entry).
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::viv_vip {

inline constexpr uint32_t kLutEntries = 1024;
inline constexpr uint32_t kLutBf16Words = 1040;           // with TP_BFLOAT16: the swapped table and 16 trailer words
inline constexpr uint32_t kLutBf16Trailer = 0x05000000;   // the first trailer word (meaning unknown, 11.8)

// fp21: bit 20 sign, bits 19:15 exponent (bias 15), bits 14:0 mantissa.
uint32_t fp21_from_f32(uint32_t f32_bits);
uint32_t f32_from_fp21(uint32_t fp21);

// e^x for a binary32 bit pattern, rounded to binary32 (+0 below the smallest denormal, +infinity above the largest finite).
uint32_t exp_f32(uint32_t x_bits);
// 1 / (1 + e^-x) in binary32 steps, as the table builder takes it.
uint32_t logistic_f32(uint32_t x_bits);

enum class LutKind : uint8_t { Relu, Absolute, Logistic };

// Fills `table` (at least kLutEntries words; kLutBf16Words with `bf16_layout`) for `kind`. `in_scale_bits` (binary32) is used by the
// logistic table only. The TP_BFLOAT16 layout applies to the logistic table only (Mesa leaves the other two as they are, 11.8): asking
// for it with another kind, a short view, or a logistic table with an in_scale that is not a positive normal number fails.
[[nodiscard]] bool build_lut(LutKind kind, uint32_t in_scale_bits, bool bf16_layout, ArrayView<uint32_t> table);

// The TP output scaling of these operations: scale = 1 / out_scale (logistic) or in_scale / out_scale (the others), rounded once more
// as 11.8 says, then the 15-bit multiplier and the 7-bit shift (VivVipTpDescriptor::alu_output_post_multiplier / alu_output_postshift).
struct TpOutputScale {
  uint32_t multiplier = 0;
  uint32_t shift = 0;
};
[[nodiscard]] bool tp_output_scale(LutKind kind, uint32_t in_scale_bits, uint32_t out_scale_bits, TpOutputScale* out);
// The same from the scale's bit pattern itself. The shift t = 0x7F - exponent is stored as a 7-bit two's-complement number (Mesa's
// encoding; a negative t scales up): false when the scale is not positive normal or t is outside [-64, 63] (scales of 2^65 and more,
// or below 2^-63).
[[nodiscard]] bool tp_output_scale_from_bits(uint32_t scale_bits, TpOutputScale* out);

}  // namespace hardware::viv_vip
