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

#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipLut.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipQuant.hpp"

namespace hardware::viv_vip {

namespace sf = emulation::softfloat;

namespace {

constexpr uint32_t kF32One = 0x3F800000;
constexpr uint64_t kF64One = 0x3FF0000000000000ull;
constexpr uint64_t kF64InvLn2 = 0x3FF71547652B82FEull;   // 1 / ln 2
constexpr uint64_t kF64Ln2Hi = 0x3FE62E42FEE00000ull;    // ln 2, upper part (k x hi is exact for |k| < 2^20)
constexpr uint64_t kF64Ln2Lo = 0x3DEA39EF35793C76ull;    // ln 2 - hi
constexpr uint32_t kTaylorTerms = 13;                    // |r| <= ln2 / 2: r^14 / 14! < 2^-60

// Rounds v / 2^shift to nearest, ties to even. v < 2^24.
uint32_t shift_round_even(uint32_t v, uint32_t shift) {
  if (shift == 0) return v;
  if (shift > 25) return 0;   // v < 2^24 < half of 2^shift
  const uint32_t q = v >> shift, rem = v & ((1u << shift) - 1u), half = 1u << (shift - 1);
  return q + ((rem > half) | ((rem == half) & (q & 1u)));
}

uint32_t fp21_slope_entry(uint32_t base, uint32_t index) { return base + index * 0x800; }

}  // namespace

uint32_t fp21_from_f32(uint32_t bits) {
  const uint32_t sign = (bits >> 31) << 20;
  const uint32_t e = (bits >> 23) & 0xFF, m = bits & 0x7FFFFF;
  uint32_t magnitude = 0;
  if (e == 0) {
    magnitude = 0;   // zero and denormals
  } else if (e == 0xFF) {
    const uint32_t nan_mantissa = (m >> 13) & 0x3FF;
    magnitude = (15u << 15) | (m == 0 ? 0 : (nan_mantissa ? nan_mantissa : 1));
  } else if (e < 127 - 14) {
    // |f| x 2^24 = (2^23 + m) x 2^(e - 126)
    magnitude = shift_round_even((1u << 23) | m, 126 - e);
  } else if (e >= 127 + 16) {
    magnitude = (0x1Eu << 15) | 0x7FFF;
  } else {
    // A mantissa that rounds up to 2^15 carries into the exponent, as the sum does.
    magnitude = ((e - 127 + 15) << 15) + shift_round_even(m, 8);
  }
  return sign | magnitude;
}

uint32_t f32_from_fp21(uint32_t v) { return (((v & 0xFFFFF) << 8) | ((v & 0x100000) << 11)) + 0x38000000; }

uint32_t exp_f32(uint32_t x_bits) {
  sf::Env env;
  const uint64_t y = sf::convert(sf::Format::F32, sf::Format::F64, x_bits, env);
  if (sf::is_nan(sf::Format::F64, y)) return 0x7FC00000;
  // e^89 overflows binary32, e^-104 is below half its smallest denormal.
  const uint64_t kUpper = 0x4056400000000000ull /* 89 */, kLower = 0xC05A000000000000ull /* -104 */;
  if (sf::compare(sf::Format::F64, y, kUpper, false, env) == sf::Order::Greater) return 0x7F800000;
  if (sf::compare(sf::Format::F64, y, kLower, false, env) == sf::Order::Less) return 0;
  const int64_t k = sf::to_int(sf::Format::F64, sf::mul(sf::Format::F64, y, kF64InvLn2, env), 32, false, env);
  const uint64_t kd = sf::from_int(sf::Format::F64, k, env);
  uint64_t r = sf::sub(sf::Format::F64, y, sf::mul(sf::Format::F64, kd, kF64Ln2Hi, env), env);
  r = sf::sub(sf::Format::F64, r, sf::mul(sf::Format::F64, kd, kF64Ln2Lo, env), env);
  // e^r = 1 + r (1 + r/2 (1 + r/3 (...)))
  uint64_t p = kF64One;
  for (uint32_t n = kTaylorTerms; n >= 1; --n) {
    const uint64_t term = sf::div(sf::Format::F64, sf::mul(sf::Format::F64, r, p, env), sf::from_int(sf::Format::F64, n, env), env);
    p = sf::add(sf::Format::F64, kF64One, term, env);
  }
  // x 2^k: |k| <= 151, so 2^k is a normal binary64.
  const uint64_t scale = static_cast<uint64_t>(1023 + k) << 52;
  const uint64_t result = sf::mul(sf::Format::F64, p, scale, env);
  return static_cast<uint32_t>(sf::convert(sf::Format::F64, sf::Format::F32, result, env));
}

uint32_t logistic_f32(uint32_t x_bits) {
  sf::Env env;
  const uint32_t e = exp_f32(static_cast<uint32_t>(sf::negate(sf::Format::F32, x_bits)));
  const uint64_t d = sf::add(sf::Format::F32, kF32One, e, env);
  return static_cast<uint32_t>(sf::div(sf::Format::F32, kF32One, d, env));
}

bool build_lut(LutKind kind, uint32_t in_scale_bits, bool bf16_layout, ArrayView<uint32_t> table) {
  if (bf16_layout && kind != LutKind::Logistic) [[unlikely]] return false;
  if (table.size() < (bf16_layout ? kLutBf16Words : kLutEntries)) [[unlikely]] return false;
  if (kind == LutKind::Logistic && !positive_normal(in_scale_bits)) [[unlikely]] return false;
  const uint32_t half = fp21_from_f32(0x3F000000), one = fp21_from_f32(kF32One), zero = 0;
  sf::Env env;
  auto logistic_entry = [&](uint32_t fp21_input) {
    const uint32_t x = static_cast<uint32_t>(sf::mul(sf::Format::F32, f32_from_fp21(fp21_input), in_scale_bits, env));
    return fp21_from_f32(logistic_f32(x));
  };
  // Entry i goes to i ^ 0x100 in the TP_BFLOAT16 layout (every pair of 256-word blocks swapped).
  const uint32_t swap = bf16_layout ? 0x100u : 0u;
  for (uint32_t i = 0; i < kLutEntries; ++i) {
    uint32_t value = 0;
    switch (kind) {
      case LutKind::Relu:
        value = i < 16 ? 0 : i < 496 ? fp21_slope_entry(0x8000, i - 16) : i < 512 ? 0xF7FFF : 0x100000;
        break;
      case LutKind::Absolute:
        value = i < 16    ? 0
                : i < 496 ? fp21_slope_entry(0x8000, i - 16)
                : i < 512 ? 0xF7FFF
                : i < 528 ? 0x100000
                : i < 1008 ? fp21_slope_entry(0x8000, i - 528)
                           : 0xF7FFF;
        break;
      case LutKind::Logistic:
        value = i < 16     ? half
                : i < 496  ? logistic_entry(fp21_slope_entry(0x8000, i - 16))
                : i < 512  ? one
                : i < 529  ? half
                : i < 1008 ? logistic_entry(fp21_slope_entry(0x108800, i - 529))
                           : zero;
        break;
    }
    table[i ^ swap] = value;
  }
  if (bf16_layout) {
    table[kLutEntries] = kLutBf16Trailer;
    for (uint32_t i = kLutEntries + 1; i < kLutBf16Words; ++i) table[i] = 0;
  }
  return true;
}

bool tp_output_scale_from_bits(uint32_t bits, TpOutputScale* out) {
  if (!positive_normal(bits)) [[unlikely]] return false;
  if ((bits & 0x80) != 0 && (bits & 0x17F) != 0) bits += 0x100;
  // t is negative for scales of 2 and more (a logistic with the usual output scale of 1/256 has 1 / out_scale = 256: t = -8). Mesa
  // writes t & 0x1F and (t >> 5) & 3, which is t as a 7-bit two's-complement number (0x78 for -8); this unit takes the field as that,
  // so t must lie in [-64, 63] (status file: a hardware test).
  const int32_t t = 0x7F - static_cast<int32_t>(bits >> 23);
  if (t < -64 || t > 63) [[unlikely]] return false;
  TpOutputScale s;
  s.multiplier = (bits >> 8) & 0x7FFF;
  s.shift = static_cast<uint32_t>(t) & 0x7F;
  if (out) *out = s;
  return true;
}

bool tp_output_scale(LutKind kind, uint32_t in_scale_bits, uint32_t out_scale_bits, TpOutputScale* out) {
  if (!positive_normal(out_scale_bits) || (kind != LutKind::Logistic && !positive_normal(in_scale_bits))) [[unlikely]] return false;
  sf::Env env;
  const uint32_t numerator = kind == LutKind::Logistic ? kF32One : in_scale_bits;
  const uint32_t scale = static_cast<uint32_t>(sf::div(sf::Format::F32, numerator, out_scale_bits, env));
  return tp_output_scale_from_bits(scale, out);
}

}  // namespace hardware::viv_vip
