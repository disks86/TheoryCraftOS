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

// IEEE binary32 arithmetic on bit patterns for the 3D state and shader encoders: the AArch64 kernel has no floating point (contract
// section 8), so every value is a uint32_t and the arithmetic is emulation::softfloat's, round to nearest even.
#pragma once
#include <stdint.h>
#include "Emulation/SoftFloat.hpp"

namespace hardware::amd_r300::fbits {

namespace sf = emulation::softfloat;

inline uint32_t add(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
inline uint32_t sub(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::sub(sf::Format::F32, a, b, env));
}
inline uint32_t mul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, a, b, env));
}
inline uint32_t div(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::div(sf::Format::F32, a, b, env));
}
inline uint32_t absolute(uint32_t a) { return a & 0x7FFFFFFFu; }
inline bool is_nan(uint32_t a) { return (a & 0x7F800000u) == 0x7F800000u && (a & 0x007FFFFFu) != 0; }
// Neither NaN nor an infinity.
inline bool finite(uint32_t a) { return (a & 0x7F800000u) != 0x7F800000u; }
// a < b (false when either is NaN).
inline bool less(uint32_t a, uint32_t b) {
  sf::Env env;
  return sf::compare(sf::Format::F32, a, b, false, env) == sf::Order::Less;
}
// Clamped to [0, 1]; NaN becomes 0.
inline uint32_t clamp01(uint32_t a) {
  if (is_nan(a) || less(a, 0)) return 0;
  return less(0x3F800000u, a) ? 0x3F800000u : a;
}
// To an unsigned integer of `bits` bits, truncated or rounded to nearest even, saturating (NaN gives 0).
inline uint32_t to_unsigned_truncate(uint32_t a, uint32_t bits) {
  sf::Env env;
  return static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, a, sf::Rounding::TowardZero, bits, true, 0, env));
}
inline uint32_t to_unsigned_round(uint32_t a, uint32_t bits) {
  sf::Env env;
  return static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, a, sf::Rounding::NearestEven, bits, true, 0, env));
}
inline uint32_t from_unsigned(uint32_t value) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_integer(sf::Format::F32, value, false, 0, env));
}
inline uint32_t from_signed(int32_t value) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_int(sf::Format::F32, value, env));
}
// To an IEEE binary16 pattern (round to nearest even).
inline uint32_t to_half(uint32_t a) {
  sf::Env env;
  return static_cast<uint32_t>(sf::convert(sf::Format::F32, sf::Format::F16, a, env)) & 0xFFFFu;
}

}  // namespace hardware::amd_r300::fbits
