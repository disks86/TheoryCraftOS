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

// 32.32 signed fixed point for the DisplayPort computations that the document gives in fixed point (Algorithms 4, the MST rate
// governor of 12.7.6). Products and quotients go through 128 bits; right shifts floor, the division truncates.
#pragma once
#include <stdint.h>

namespace hardware::qcom_display::fixed {

using Fp = int64_t;
inline constexpr Fp kOne = Fp{1} << 32;
constexpr Fp fp(int64_t v) { return v * kOne; }
constexpr Fp fp_frac(int64_t num, int64_t den) { return static_cast<Fp>((static_cast<__int128>(num) << 32) / den); }
constexpr Fp mul(Fp a, Fp b) { return static_cast<Fp>((static_cast<__int128>(a) * b) >> 32); }
constexpr Fp div(Fp a, Fp b) { return static_cast<Fp>((static_cast<__int128>(a) << 32) / b); }
constexpr int64_t floor_int(Fp a) { return a >> 32; }
constexpr int64_t ceil_int(Fp a) { return (a + kOne - 1) >> 32; }
constexpr Fp fp_abs(Fp a) { return a < 0 ? -a : a; }
constexpr Fp frac_part(Fp a) { return a & (kOne - 1); }

}  // namespace hardware::qcom_display::fixed
