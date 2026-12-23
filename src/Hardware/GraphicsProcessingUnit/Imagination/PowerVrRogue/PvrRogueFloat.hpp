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

// IEEE-754 binary32 arithmetic on bit patterns, in integers, for the few values the PowerVR Rogue user-mode side computes (viewport transform
// words, ISP merge values: docs/Hardware/Imagination/PowerVrRogue.md section 11). The unit is built for AArch64 (-mgeneral-regs-only) and RV64IMAC,
// so no float may appear, and emulation::softfloat is not in the RISC-V image. Every operation rounds once, to nearest even, as the CPU's float
// arithmetic does (Mesa computes these values in float); NaN operands give a quiet NaN, infinities follow IEEE rules, denormals are kept.
#pragma once
#include <stdint.h>

namespace hardware::pvr_rogue::f32 {

inline constexpr uint32_t kDefaultNaN = 0x7FC00000;
inline constexpr uint32_t kOne = 0x3F800000;

uint32_t add(uint32_t a, uint32_t b);
uint32_t sub(uint32_t a, uint32_t b);
// a / 2 (exact unless the result is a denormal).
uint32_t half(uint32_t a);
// a / b.
uint32_t div(uint32_t a, uint32_t b);
// num / den * 2^exp2, rounded once (num and den unsigned, den not zero and below 2^32). False for den out of range.
[[nodiscard]] bool from_ratio(uint64_t num, uint64_t den, int32_t exp2, bool negative, uint32_t* out);
// An unsigned integer, rounded.
uint32_t from_uint(uint64_t value);
bool is_nan(uint32_t a);

}  // namespace hardware::pvr_rogue::f32
