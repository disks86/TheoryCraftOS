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

// IEEE single-precision arithmetic on bit patterns for the InitData values (Agx.md 8.5: "the 1 / x coefficients are single-precision
// floats"). The AArch64 kernel is built without floating-point registers, so every value is a uint32_t bit pattern and the arithmetic is
// emulation::softfloat's (round to nearest even, the default of the CPU the reference driver computes on).
#pragma once
#include <stdint.h>
#include "Emulation/SoftFloat.hpp"

namespace hardware::agx::f32 {

inline constexpr uint32_t kZero = 0x00000000, kOne = 0x3F800000;

inline uint32_t from_int(int64_t value) {
  emulation::softfloat::Env env;
  return static_cast<uint32_t>(emulation::softfloat::from_int(emulation::softfloat::Format::F32, value, env));
}
inline uint32_t add(uint32_t a, uint32_t b) {
  emulation::softfloat::Env env;
  return static_cast<uint32_t>(emulation::softfloat::add(emulation::softfloat::Format::F32, a, b, env));
}
inline uint32_t sub(uint32_t a, uint32_t b) {
  emulation::softfloat::Env env;
  return static_cast<uint32_t>(emulation::softfloat::sub(emulation::softfloat::Format::F32, a, b, env));
}
inline uint32_t mul(uint32_t a, uint32_t b) {
  emulation::softfloat::Env env;
  return static_cast<uint32_t>(emulation::softfloat::mul(emulation::softfloat::Format::F32, a, b, env));
}
inline uint32_t div(uint32_t a, uint32_t b) {
  emulation::softfloat::Env env;
  return static_cast<uint32_t>(emulation::softfloat::div(emulation::softfloat::Format::F32, a, b, env));
}
inline uint32_t negate(uint32_t a) { return a ^ 0x80000000u; }
// 1 / x for an integer x (callers refuse x = 0 before).
inline uint32_t reciprocal(uint32_t x) { return div(kOne, from_int(x)); }
inline uint32_t one_minus(uint32_t a) { return sub(kOne, a); }

}  // namespace hardware::agx::f32
