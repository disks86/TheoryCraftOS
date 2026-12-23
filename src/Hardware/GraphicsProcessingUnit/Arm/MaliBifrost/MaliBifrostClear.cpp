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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostClear.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostSrgbTable.hpp"

namespace hardware::mali_bifrost {

namespace {

namespace sf = emulation::softfloat;

constexpr uint32_t kOne = 0x3F800000u;
constexpr uint32_t kMinusOne = 0xBF800000u;

constexpr bool is_nan(uint32_t bits) { return (bits & 0x7F800000u) == 0x7F800000u && (bits & 0x007FFFFFu) != 0; }
// [0, 1], NaN 0 (-0 is 0).
constexpr uint32_t saturate(uint32_t bits) {
  if (is_nan(bits) || (bits >> 31) != 0) return 0;
  return bits > kOne ? kOne : bits;
}

// The tile-buffer layouts of the Color Buffer Internal Formats 1 to 6: integer and fraction bits of R, G, B, A (Mesa's table; 32 bits in all).
struct TibLayout {
  uint8_t int_bits[4];
  uint8_t frac_bits[4];
};
constexpr TibLayout kTibLayouts[7] = {
    {{0, 0, 0, 0}, {0, 0, 0, 0}},        // 0: raw value (not a blendable layout)
    {{8, 8, 8, 8}, {0, 0, 0, 0}},        // R8G8B8A8
    {{10, 10, 10, 2}, {0, 0, 0, 0}},     // R10G10B10A2
    {{8, 8, 8, 2}, {2, 2, 2, 0}},        // R8G8B8A2
    {{4, 4, 4, 4}, {4, 4, 4, 4}},        // R4G4B4A4
    {{5, 6, 5, 0}, {5, 4, 5, 2}},        // R5G6B5A0
    {{5, 5, 5, 1}, {5, 5, 5, 1}},        // R5G5B5A1
};

constexpr uint32_t sign_extend_mask(uint64_t value, uint32_t bits) { return static_cast<uint32_t>(value & ((uint64_t{1} << bits) - 1)); }

uint32_t snorm_from_float_bits(uint32_t bits, uint32_t width) {
  sf::Env env;
  if (is_nan(bits)) return 0;
  // Clamp to [-1, 1]: positive values above 1 compare above kOne as integers, negative ones below -1 above kMinusOne.
  if ((bits >> 31) == 0 && bits > kOne) bits = kOne;
  if ((bits >> 31) != 0 && bits > kMinusOne) bits = kMinusOne;
  const uint32_t scale = (1u << (width - 1)) - 1;
  const uint64_t product = sf::mul(sf::Format::F32, bits, sf::from_int(sf::Format::F32, scale, env), env);
  const uint64_t value = sf::to_integer_saturating(sf::Format::F32, product, sf::Rounding::NearestEven, width, false, 0, env);
  return sign_extend_mask(value, width);
}

uint32_t integer_from_float_bits(uint32_t bits, uint32_t width, bool is_signed) {
  sf::Env env;
  const uint64_t value = sf::to_integer_saturating(sf::Format::F32, bits, sf::Rounding::TowardZero, width, !is_signed, 0, env);
  return sign_extend_mask(value, width);
}

uint32_t half_from_float_bits(uint32_t bits) {
  sf::Env env;
  return static_cast<uint32_t>(sf::convert(sf::Format::F32, sf::Format::F16, bits, env)) & 0xFFFFu;
}

// One channel of a raw pixel, `width` bits.
uint32_t raw_channel(const FormatInfo& format, uint32_t bits, uint32_t width) {
  switch (format.kind) {
    case FormatKind::Float: return width == 32 ? bits : half_from_float_bits(bits);
    case FormatKind::Unorm: return unorm_from_float_bits(bits, width >= 32 ? 0xFFFFFFFFu : (1u << width) - 1);
    case FormatKind::Snorm: return snorm_from_float_bits(bits, width);
    case FormatKind::Uint: return integer_from_float_bits(bits, width, false);
    case FormatKind::Sint: return integer_from_float_bits(bits, width, true);
    default: return 0;
  }
}

void replicate(const uint32_t pixel[4], uint32_t bytes, uint32_t out[4]) {
  uint32_t word = pixel[0];
  if (bytes == 1) word = (pixel[0] & 0xFF) * 0x01010101u;
  if (bytes == 2) word = (pixel[0] & 0xFFFF) * 0x00010001u;
  for (uint32_t i = 0; i < 4; ++i) {
    out[i] = bytes <= 4 ? word : bytes == 8 ? pixel[i & 1] : pixel[i];
  }
}

[[nodiscard]] bool pack_raw(const FormatInfo& format, const uint32_t rgba[4], uint32_t out[4]) {
  uint32_t pixel[4] = {0, 0, 0, 0};
  const uint32_t bytes = format.block_bytes;
  if (bytes != 1 && bytes != 2 && bytes != 4 && bytes != 8 && bytes != 16) [[unlikely]] return false;
  if (format.format == graphics::Format::R11G11B10Float) {
    pixel[0] = unsigned_small_float(rgba[0], 6) | unsigned_small_float(rgba[1], 6) << 11 | unsigned_small_float(rgba[2], 5) << 22;
  } else if (format.format == graphics::Format::R10G10B10A2Uint) {
    pixel[0] = integer_from_float_bits(rgba[0], 10, false) | integer_from_float_bits(rgba[1], 10, false) << 10 |
               integer_from_float_bits(rgba[2], 10, false) << 20 | integer_from_float_bits(rgba[3], 2, false) << 30;
  } else {
    // Channels of one width in R, G, B, A order (the raw formats' memory orders are R, RG, RGB and RGBA).
    const uint32_t width = format.block_bytes * 8u / format.components;
    if (width != 8 && width != 16 && width != 32) [[unlikely]] return false;
    for (uint32_t c = 0; c < format.components; ++c) {
      const uint32_t position = c * width;
      pixel[position / 32] |= raw_channel(format, rgba[c], width) << (position % 32);
    }
  }
  replicate(pixel, bytes, out);
  return true;
}

}  // namespace

uint32_t unorm_from_float_bits(uint32_t bits, uint32_t scale) {
  sf::Env env;
  const uint32_t clamped = saturate(bits);
  const uint64_t product = sf::mul(sf::Format::F32, clamped, sf::from_int(sf::Format::F32, scale, env), env);
  return static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, product, sf::Rounding::NearestEven, 32, true, 0, env));
}

uint32_t srgb_encode_8bit(uint32_t linear_bits) {
  const uint32_t v = saturate(linear_bits);
  // The number of thresholds at or below v (positive binary32 values order like their bits).
  uint32_t lo = 0, hi = 255;
  while (lo < hi) {
    const uint32_t mid = (lo + hi) / 2;
    if (kSrgbThresholds[mid] <= v) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

uint32_t unsigned_small_float(uint32_t bits, uint32_t mantissa_bits) {
  const uint32_t exponent_mask = 0x1Fu << mantissa_bits;
  const uint32_t infinity = exponent_mask;
  if (is_nan(bits)) return infinity | (1u << (mantissa_bits - 1));
  if ((bits >> 31) != 0) return 0;
  if ((bits & 0x7F800000u) == 0x7F800000u) return infinity;
  const int32_t exponent = static_cast<int32_t>((bits >> 23) & 0xFF) - 127;
  const uint32_t mantissa = bits & 0x7FFFFFu;
  if (exponent > 15) return infinity;
  // The value as a fixed-point significand at the small float's precision, then round to nearest even.
  uint64_t significand = 0;
  uint32_t drop = 0;   // bits below the small float's last mantissa bit
  int32_t small_exponent = exponent + 15;
  if (small_exponent >= 1) {
    significand = (uint64_t{1} << 23) | mantissa;
    drop = 23 - mantissa_bits;
  } else {
    // Denormal: value = significand x 2^(1 - 15 - mantissa_bits).
    if ((bits & 0x7F800000u) == 0) return 0;   // (a binary32 denormal is far below the smallest small-float denormal)
    significand = (uint64_t{1} << 23) | mantissa;
    const int32_t shift = 23 - static_cast<int32_t>(mantissa_bits) + (1 - small_exponent);
    if (shift > 40) return 0;
    drop = static_cast<uint32_t>(shift);
    small_exponent = 0;
  }
  const uint64_t half = uint64_t{1} << (drop - 1);
  const uint64_t remainder = significand & ((uint64_t{1} << drop) - 1);
  uint64_t kept = significand >> drop;
  if (remainder > half || (remainder == half && (kept & 1) != 0)) ++kept;
  uint32_t result = 0;
  if (small_exponent == 0) {
    // Denormal (possibly rounded up into the smallest normal: kept == 1 << mantissa_bits gives exponent 1, mantissa 0).
    result = static_cast<uint32_t>(kept);
  } else {
    // kept holds the implicit bit at 1 << mantissa_bits; rounding may carry into the next exponent.
    uint32_t e = static_cast<uint32_t>(small_exponent);
    if (kept >> (mantissa_bits + 1)) {
      kept >>= 1;
      ++e;
    }
    if (e >= 31) return infinity;
    result = e << mantissa_bits | (static_cast<uint32_t>(kept) & ((1u << mantissa_bits) - 1));
  }
  return result;
}

bool pack_clear_color(const FormatInfo& format, const uint32_t rgba[4], bool dithered, uint32_t out[4]) {
  if (!format.renderable || format.kind == FormatKind::Compressed || format.kind == FormatKind::Depth) [[unlikely]] return false;
  if (!format.blendable) return pack_raw(format, rgba, out);
  if (format.internal_format == 0 || format.internal_format >= sizeof(kTibLayouts) / sizeof(kTibLayouts[0])) [[unlikely]] return false;
  const TibLayout& layout = kTibLayouts[format.internal_format];
  const bool has_alpha = format.memory.a < 4;
  uint32_t word = 0, position = 0;
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t int_bits = layout.int_bits[c], frac_bits = layout.frac_bits[c];
    const uint32_t value_bits = c == 3 && !has_alpha ? kOne : rgba[c];
    const uint32_t max = (1u << int_bits) - 1;
    uint32_t fixed = 0;
    if (format.srgb && c < 3) {
      // The sRGB formats keep 8 integer bits and no fraction.
      if (int_bits != 8 || frac_bits != 0) [[unlikely]] return false;
      fixed = srgb_encode_8bit(value_bits);
    } else if (dithered) {
      fixed = unorm_from_float_bits(value_bits, max << frac_bits);
    } else {
      fixed = unorm_from_float_bits(value_bits, max) << frac_bits;
    }
    word |= fixed << position;
    position += int_bits + frac_bits;
  }
  for (uint32_t i = 0; i < 4; ++i) out[i] = word;
  return true;
}

}  // namespace hardware::mali_bifrost
