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

// The Ethos-U scale arithmetic (docs/Hardware/Arm/EthosU.Formats.md 5.1-5.4, EthosU.md 11.4) on integers only: scales arrive as the bit patterns of
// IEEE-754 singles (the interface's NpuQuantization) and are turned into the multiplier/shift pairs the hardware consumes without a floating-point
// instruction, because the AArch64 kernel is built without floating-point registers (contract section 8).
//
// Where Mesa computes a real ratio in single or double precision and then takes it apart with frexp, this file divides the 24-bit mantissas exactly
// (hardware::quantized::multiplier_of_ratio / multiplier_of_product_ratio round the quotient to nearest at 31 bits), so a multiplier may differ from
// Mesa's by one unit in the last place where Mesa's float product was itself rounded. That is far below one output step.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUIdentity.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"

namespace hardware::ethos_u {

// value ~= multiplier * 2^-shift, the pair a scale command or a bias/scale record carries.
struct ScalePair {
  uint32_t multiplier = 0;
  uint8_t shift = 0;
};

// Width of a multiplier: 32 bits on U55/U65, 31 on U85 (10.4, Formats 1).
constexpr uint32_t multiplier_bits(Product product) { return product == Product::U85 ? 31 : 32; }

// 5.1 steps 2-5 for a value already split into a 31-bit mantissa and a shift (FixedMultiplier: 2^30 <= multiplier < 2^31). `reduced`: the 16-bit
// variant of step 3. False when the result does not fit the hardware: a shift still below 0 after step 5 (a scale of 2^32 or more), or a multiplier
// wider than `bits`.
[[nodiscard]] bool quantise(const quantized::FixedMultiplier& value, bool reduced, uint32_t bits, ScalePair* out);
// a / b and a * b / c of scales given as float32 bit patterns, quantised (5.1). False for an unusable scale or one quantise() refuses.
[[nodiscard]] bool quantise_ratio(uint32_t a_bits, uint32_t b_bits, bool reduced, uint32_t bits, ScalePair* out);
[[nodiscard]] bool quantise_product_ratio(uint32_t a_bits, uint32_t b_bits, uint32_t c_bits, bool reduced, uint32_t bits, ScalePair* out);

// 5.2: the output scale of an average (or U85 SUM) pooling over `kernel_elements` positions from an IFM of scale `ifm_bits` to an OFM of scale
// `ofm_bits`. False when the ratio is too far from 1 for the formula (its shift leaves 0..62 or its multiplier leaves `multiplier_bits`).
[[nodiscard]] bool average_pool_scale(Product product, uint32_t ifm_bits, uint32_t ofm_bits, uint32_t kernel_elements, ScalePair* out);
// 5.2 last paragraph: the scale of a 1x1 pass-through copy: quantise(ifm / ofm); on U55/U65 a result of exactly 1.0 uses the average-pool formula.
[[nodiscard]] bool copy_scale(Product product, uint32_t ifm_bits, uint32_t ofm_bits, ScalePair* out);

// 5.3: the three scale commands of an elementwise ADD or SUB.
struct AddScales {
  ScalePair opa, opb, ofm;
  uint8_t opa_dbl_rnd = 0, opb_dbl_rnd = 0;   // U85: the dbl_rnd field of OPA_SCALE / OPB_SCALE (the input shift, 20)
  // U55/U65: IFM_PRECISION.scale_mode (10.4): 1 = OPA_SCALE applies to operand A (the IFM), 2 = to operand B (IFM2). U85: 0 (not used).
  uint8_t scale_mode = 0;
  bool identity = false;                      // all three scales equal: every multiplier 1, no shift
};
inline constexpr uint32_t kElementwiseInputShift = 20;   // 5.3: input_shift for 8-bit operands
// `a_bits` is the IFM's scale, `b_bits` IFM2's, `out_bits` the OFM's. False for an unusable scale or a ratio quantise() refuses.
[[nodiscard]] bool add_scales(Product product, uint32_t a_bits, uint32_t b_bits, uint32_t out_bits, AddScales* out);
// 5.3: MUL: quantise(a * b / out).
[[nodiscard]] bool mul_scale(Product product, uint32_t a_bits, uint32_t b_bits, uint32_t out_bits, ScalePair* out);

// --- 5.4 rounding

enum class RoundMode : uint8_t {
  DoubleSymmetric = 0,       // TFLite's double rounding (U85 round_mode_ofm 0, U65 round_mode 0)
  Natural = 1,               // round half up (U85 1, U65 2)
  DoubleAsymmetric = 2,      // U85 2
  Symmetric = 3,             // round half away from zero (U85 3)
  TruncateTowardsZero = 4,   // U85 4, U65 1
  TruncateTowardsMinusInfinity = 5,   // U85 5
};
// The U55/U65 `round_mode` field (IFM_PRECISION / OFM_PRECISION bits 15:14, 10.4) of a mode, or false when that device has no such mode.
[[nodiscard]] bool u65_round_code(RoundMode mode, uint8_t* code);
// The mode a U55/U65 field value means, or false for 3 (not defined).
[[nodiscard]] bool u65_round_mode(uint8_t code, RoundMode* mode);
// A U85 round_mode_ofm field value (0-5), or false for 6 and 7.
[[nodiscard]] bool u85_round_mode(uint8_t code, RoundMode* mode);

// 5.4: (x * multiplier + a) >> shift with the added amount of the mode, exactly (no intermediate overflow: 128-bit arithmetic). `dbl_rnd` is the
// OFM_SCALE field (0 on the U55/U65, which have none). shift 0: x * multiplier unrounded.
int64_t scale_and_round(int64_t x, uint32_t multiplier, uint32_t shift, RoundMode mode, uint32_t dbl_rnd);

}  // namespace hardware::ethos_u
