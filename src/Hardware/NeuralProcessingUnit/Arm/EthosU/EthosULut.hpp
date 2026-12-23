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

// 8-bit lookup-table activations (docs/Hardware/Arm/EthosU.md 11.5, EthosU.Formats.md 6): the tables and where they live.
//
// - A table is 256 bytes; entry i is the output for the input value q_min + i (q_min = -128 signed, 0 unsigned), so for int8 the entry of -128 comes
//   first (Formats 6). An entry is computed as Mesa does: clamp(round(out_zp + f(in_scale * (x - in_zp)) / out_scale), q_min, q_max), round half away
//   from zero, for sigmoid, tanh, exp and leaky ReLU, or copied from a TOSA-style 256-value table.
// - The real arithmetic is IEEE binary64 done in integers (src/Emulation/SoftFloat): the AArch64 kernel has no floating-point registers (contract 8)
//   and no libm. exp is range-reduced by ln 2 (Cody-Waite split) and summed as a degree-16 Taylor series on |r| <= ln 2 / 2; its error is a few units
//   in the last place of a double, far below the 1/256 steps of a table, so an entry can differ from one built with the host's libm only where the
//   exact value lies within 1e-15 of a rounding tie.
// - Where a table lives (11.5): U55/U65: the last 2 KiB of each core's SHRAM, slot n at shram - 2048 + 256 n (U65: 47104 + 256 n); U85: the internal
//   LUT memory, table number n at 256 n. Eight slots on every device. It is loaded by a DMA from an external region (destination 0x103) before the
//   first operation that uses it (EthosUCompiler: attach_lut).
// - Not built: 16-bit piecewise-linear tables (Formats 6.1: the rounding of the interpolation is not documented, 19) and the wide U85 tables
//   (s8 -> s16 / s32, softmax): LutError::Unsupported.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUIdentity.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::ethos_u {

inline constexpr uint32_t kLutBytes = 256;
inline constexpr uint32_t kLutSlots = 8;
inline constexpr uint32_t kLutAreaBytes = kLutBytes * kLutSlots;   // 2 KiB

enum class LutFunction : uint8_t {
  Sigmoid,     // 1 / (1 + e^-x)
  Tanh,
  Exp,
  LeakyRelu,   // x >= 0 ? x : alpha x
  Table,       // the 256 output values given, in entry order (TOSA int8 TABLE)
};

enum class LutError : uint8_t {
  None,
  BadScale,       // a scale that is zero, negative, infinite or NaN
  BadZeroPoint,   // a zero point outside the 8-bit type
  BadTable,       // Table: not exactly 256 values
  BadSlot,        // slot 8 or above
  Unsupported,    // a table the NPU or this builder does not do (see the header)
};
const char* lut_error_name(LutError error);

// How an 8-bit value stands for a real number: real = scale * (value - zero_point); scale is the bit pattern of an IEEE single.
struct LutQuantization {
  uint32_t scale_bits = 0;
  int32_t zero_point = 0;
};

struct LutRequest {
  LutFunction function = LutFunction::Sigmoid;
  bool is_signed = false;           // int8 in and out (else uint8)
  LutQuantization input, output;    // unused for Table
  uint32_t alpha_bits = 0;          // LeakyRelu: alpha as single bits (any finite value, negative too)
  ArrayView<const uint8_t> values;  // Table: 256 entries (signed tables as two's complement)
};

// Fills `table` (256 bytes, entry order of Formats 6).
[[nodiscard]] LutError build_lut8(const LutRequest& request, ArrayView<uint8_t> table);

// The internal address of slot `slot` (11.5); false for a slot of 8 or above, or a U55/U65 without the 2 KiB.
[[nodiscard]] bool lut_internal_address(const Identity& identity, uint32_t slot, uint64_t* address);

// e^x for binary64 bits, in integers (exposed for the tests).
uint64_t soft_exp(uint64_t x);

}  // namespace hardware::ethos_u
