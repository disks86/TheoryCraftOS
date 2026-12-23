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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosULut.hpp"
#include "Emulation/SoftFloat.hpp"

namespace hardware::ethos_u {

namespace sf = emulation::softfloat;

namespace {

constexpr sf::Format kF64 = sf::Format::F64;
constexpr uint64_t kOne = 0x3FF0000000000000ull;
constexpr uint64_t kZero = 0;
constexpr uint64_t kInfinity = 0x7FF0000000000000ull;
constexpr uint64_t kInverseLn2 = 0x3FF71547652B82FEull;   // 1 / ln 2
constexpr uint64_t kLn2High = 0x3FE62E42FEE00000ull;      // ln 2, the high part: 32 trailing zero bits, so k * kLn2High is exact for |k| < 2^21
constexpr uint64_t kLn2Low = 0x3DEA39EF35793C76ull;       // ln 2 - kLn2High
constexpr uint64_t kExpOverflow = 0x40862E42FEFA39EFull;  // 709.78...: above it e^x is beyond the largest double
constexpr uint64_t kExpUnderflow = 0xC0874910D52D3051ull; // -745.13...: below it e^x rounds to 0
constexpr uint32_t kTaylorTerms = 16;

bool less(uint64_t a, uint64_t b) {
  sf::Env env;
  return sf::compare(kF64, a, b, false, env) == sf::Order::Less;
}
uint64_t add(uint64_t a, uint64_t b) {
  sf::Env env;
  return sf::add(kF64, a, b, env);
}
uint64_t sub(uint64_t a, uint64_t b) {
  sf::Env env;
  return sf::sub(kF64, a, b, env);
}
uint64_t mul(uint64_t a, uint64_t b) {
  sf::Env env;
  return sf::mul(kF64, a, b, env);
}
uint64_t div(uint64_t a, uint64_t b) {
  sf::Env env;
  return sf::div(kF64, a, b, env);
}
uint64_t from_int(int64_t v) {
  sf::Env env;
  return sf::from_int(kF64, v, env);
}
uint64_t from_single(uint32_t bits) {
  sf::Env env;
  return sf::convert(sf::Format::F32, kF64, bits, env);
}
// 2^m for -1022 <= m <= 1023.
constexpr uint64_t power_of_two(int32_t m) { return static_cast<uint64_t>(m + 1023) << 52; }

// A scale the interface allows: a positive, finite, normal or subnormal single.
bool scale_ok(uint32_t bits) { return bits != 0 && (bits >> 31) == 0 && ((bits >> 23) & 0xFF) != 0xFF; }

}  // namespace

const char* lut_error_name(LutError error) {
  switch (error) {
    case LutError::None: return "ok";
    case LutError::BadScale: return "bad scale";
    case LutError::BadZeroPoint: return "zero point outside the type";
    case LutError::BadTable: return "a table needs 256 values";
    case LutError::BadSlot: return "no such LUT slot";
    case LutError::Unsupported: return "table not supported";
  }
  return "?";
}

uint64_t soft_exp(uint64_t x) {
  if (sf::is_nan(kF64, x)) [[unlikely]] return x;
  if (less(kExpOverflow, x)) return kInfinity;
  if (less(x, kExpUnderflow)) return kZero;
  // x = k ln 2 + r, |r| <= ln 2 / 2 (k to nearest; ties away, either is fine).
  sf::Env env;   // (rounding to nearest: to_int rounds as the environment says)
  const int64_t k = sf::to_int(kF64, mul(x, kInverseLn2), 64, false, env);
  const uint64_t kd = from_int(k);
  const uint64_t r = sub(sub(x, mul(kd, kLn2High)), mul(kd, kLn2Low));
  // e^r = 1 + r (1 + r/2 (1 + r/3 (... (1 + r/16)))): Horner form of the Taylor series; the omitted term is below r^17 / 17! < 2^-60.
  uint64_t sum = kOne;
  for (uint32_t n = kTaylorTerms; n >= 1; --n) sum = add(kOne, div(mul(sum, r), from_int(n)));
  // Times 2^k in two steps, each a normal power of two (|k| <= 1075).
  const int32_t k1 = static_cast<int32_t>(k / 2), k2 = static_cast<int32_t>(k - k / 2);
  return mul(mul(sum, power_of_two(k1)), power_of_two(k2));
}

LutError build_lut8(const LutRequest& request, ArrayView<uint8_t> table) {
  if (table.size() < kLutBytes) [[unlikely]] return LutError::BadTable;
  const int32_t q_min = request.is_signed ? -128 : 0, q_max = request.is_signed ? 127 : 255;
  if (request.function == LutFunction::Table) {
    if (request.values.size() != kLutBytes) [[unlikely]] return LutError::BadTable;
    if (!table.first(kLutBytes).copy_from(request.values)) [[unlikely]] return LutError::BadTable;
    return LutError::None;
  }
  if (!scale_ok(request.input.scale_bits) || !scale_ok(request.output.scale_bits)) [[unlikely]] return LutError::BadScale;
  if (request.input.zero_point < q_min || request.input.zero_point > q_max || request.output.zero_point < q_min || request.output.zero_point > q_max)
      [[unlikely]] {
    return LutError::BadZeroPoint;
  }
  if (request.function == LutFunction::LeakyRelu && ((request.alpha_bits >> 23) & 0xFF) == 0xFF) [[unlikely]] return LutError::BadScale;
  const uint64_t in_scale = from_single(request.input.scale_bits);
  const uint64_t out_scale = from_single(request.output.scale_bits);
  const uint64_t out_zero = from_int(request.output.zero_point);
  const uint64_t alpha = from_single(request.alpha_bits);
  const uint64_t two = power_of_two(1);
  for (uint32_t i = 0; i < kLutBytes; ++i) {
    const int32_t q = q_min + static_cast<int32_t>(i);
    const uint64_t x = mul(in_scale, from_int(q - request.input.zero_point));
    uint64_t y = kZero;
    switch (request.function) {
      case LutFunction::Sigmoid: y = div(kOne, add(kOne, soft_exp(sf::negate(kF64, x)))); break;
      case LutFunction::Tanh: {
        // tanh |x| = (1 - e^-2|x|) / (1 + e^-2|x|), with the sign of x.
        const uint64_t t = soft_exp(sf::negate(kF64, mul(two, sf::absolute(kF64, x))));
        const uint64_t magnitude = div(sub(kOne, t), add(kOne, t));
        y = less(x, kZero) ? sf::negate(kF64, magnitude) : magnitude;
        break;
      }
      case LutFunction::Exp: y = soft_exp(x); break;
      case LutFunction::LeakyRelu: y = less(x, kZero) ? mul(alpha, x) : x; break;
      case LutFunction::Table: break;
    }
    // round(out_zp + y / out_scale), half away from zero, then the type's range (an infinite y saturates).
    const uint64_t v = add(out_zero, div(y, out_scale));
    sf::Env env;
    const int64_t rounded = static_cast<int32_t>(sf::to_integer_saturating(kF64, v, sf::Rounding::TieAway, 32, false, 0, env));
    const int64_t clamped = rounded < q_min ? q_min : rounded > q_max ? q_max : rounded;
    table[i] = static_cast<uint8_t>(static_cast<uint32_t>(clamped) & 0xFF);
  }
  return LutError::None;
}

bool lut_internal_address(const Identity& identity, uint32_t slot, uint64_t* address) {
  if (slot >= kLutSlots) [[unlikely]] return false;
  if (identity.product == Product::U85) {
    *address = uint64_t{slot} * kLutBytes;
    return true;
  }
  const uint32_t cores = identity.cores ? identity.cores : 1;
  const uint64_t shram = uint64_t{identity.shram_kib} * 1024 / cores;
  if (shram < kLutAreaBytes) [[unlikely]] return false;
  *address = shram - kLutAreaBytes + uint64_t{slot} * kLutBytes;
  return true;
}

}  // namespace hardware::ethos_u
