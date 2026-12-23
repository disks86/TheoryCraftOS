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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUScale.hpp"

namespace hardware::ethos_u {

namespace {

// An unsigned integer of up to 256 bits in 32-bit limbs (least significant first): enough for a 24-bit mantissa times a 62-bit factor shifted by up
// to 64 bits. Only what 5.2 needs: multiply two 64-bit values, shift, and divide by a value below 2^32 rounding up.
struct Wide {
  uint32_t limb[8] = {};

  static Wide product(uint64_t a, uint64_t b) {
    Wide w;
    const uint32_t a_limbs[2] = {static_cast<uint32_t>(a), static_cast<uint32_t>(a >> 32)};
    const uint32_t b_limbs[2] = {static_cast<uint32_t>(b), static_cast<uint32_t>(b >> 32)};
    for (uint32_t i = 0; i < 2; ++i) {
      uint64_t carry = 0;
      for (uint32_t j = 0; j < 2; ++j) {
        const uint64_t t = uint64_t{a_limbs[i]} * b_limbs[j] + w.limb[i + j] + carry;
        w.limb[i + j] = static_cast<uint32_t>(t);
        carry = t >> 32;
      }
      w.limb[i + 2] = static_cast<uint32_t>(carry);
    }
    return w;
  }
  // Left shift; false if a bit would leave the 256 bits.
  [[nodiscard]] bool shift_left(uint32_t bits) {
    for (uint32_t b = 0; b < bits; ++b) {
      if (limb[7] >> 31) [[unlikely]] return false;
      for (uint32_t i = 7; i > 0; --i) limb[i] = (limb[i] << 1) | (limb[i - 1] >> 31);
      limb[0] <<= 1;
    }
    return true;
  }
  // ceil(this / 2^bits).
  void shift_right_ceil(uint32_t bits) {
    for (uint32_t b = 0; b < bits; ++b) {
      const bool lost = (limb[0] & 1) != 0;
      for (uint32_t i = 0; i < 7; ++i) limb[i] = (limb[i] >> 1) | (limb[i + 1] << 31);
      limb[7] >>= 1;
      if (lost) add_one();
    }
  }
  void add_one() {
    for (uint32_t& l : limb) {
      if (++l != 0) break;
    }
  }
  // ceil(this / divisor), divisor in 1 .. 2^32 - 1.
  void divide_ceil(uint32_t divisor) {
    uint64_t remainder = 0;
    for (uint32_t i = 8; i-- > 0;) {
      const uint64_t t = (remainder << 32) | limb[i];
      limb[i] = static_cast<uint32_t>(t / divisor);
      remainder = t % divisor;
    }
    if (remainder != 0) add_one();
  }
  [[nodiscard]] bool to_u64(uint64_t* out) const {
    for (uint32_t i = 2; i < 8; ++i) {
      if (limb[i] != 0) return false;
    }
    *out = uint64_t{limb[0]} | (uint64_t{limb[1]} << 32);
    return true;
  }
};

// ceil(a * b * 2^d / divisor) for a, b < 2^64, |d| <= 64, divisor in 1 .. 2^32 - 1. False if the result does not fit 64 bits.
bool ceil_scaled(uint64_t a, uint64_t b, int32_t d, uint32_t divisor, uint64_t* out) {
  if (d > 64 || d < -64) [[unlikely]] return false;
  Wide w = Wide::product(a, b);
  if (d > 0) {
    if (!w.shift_left(static_cast<uint32_t>(d))) [[unlikely]] return false;
  } else if (d < 0) {
    w.shift_right_ceil(static_cast<uint32_t>(-d));   // ceil(ceil(x / 2^s) / q) == ceil(x / (2^s q)) for positive integers
  }
  w.divide_ceil(divisor);
  return w.to_u64(out);
}

// floor(log2(v)), v > 0.
int32_t log2_floor(uint64_t v) { return 63 - __builtin_clzll(v); }

}  // namespace

bool quantise(const quantized::FixedMultiplier& value, bool reduced, uint32_t bits, ScalePair* out) {
  if (value.multiplier == 0 || bits == 0 || bits > 32) [[unlikely]] return false;
  uint64_t multiplier = value.multiplier;
  int64_t shift = value.shift;
  // Step 2 is what FixedMultiplier already holds: round(m * 2^31) with m in [0.5, 1), and shift = 31 - e.
  if (reduced) {   // step 3
    multiplier = (multiplier >> 16) + ((multiplier >> 15) & 1);
    if (multiplier > 0x7FFF) multiplier = 0x7FFF;
    shift -= 16;
  }
  if (shift > 63) {   // step 4
    const int64_t excess = shift - 63;
    if (excess < 64 && multiplier > (uint64_t{1} << excess)) {
      multiplier >>= excess;
      shift = 63;
    } else {
      multiplier = 0;
      shift = 0;
    }
  }
  if (shift < 0) {   // step 5
    const int64_t room = shift + 32;
    if (room <= 0 || multiplier >= (uint64_t{1} << room)) [[unlikely]] return false;   // 2^32 or more: no 6-bit shift can hold it
    multiplier <<= -shift;
    shift = 0;
  }
  if (bits < 32 && multiplier >= (uint64_t{1} << bits)) [[unlikely]] return false;
  if (multiplier > 0xFFFFFFFFu) [[unlikely]] return false;
  out->multiplier = static_cast<uint32_t>(multiplier);
  out->shift = static_cast<uint8_t>(shift);
  return true;
}

bool quantise_ratio(uint32_t a_bits, uint32_t b_bits, bool reduced, uint32_t bits, ScalePair* out) {
  quantized::FixedMultiplier f;
  if (!quantized::multiplier_of_ratio(a_bits, b_bits, &f)) [[unlikely]] return false;
  return quantise(f, reduced, bits, out);
}

bool quantise_product_ratio(uint32_t a_bits, uint32_t b_bits, uint32_t c_bits, bool reduced, uint32_t bits, ScalePair* out) {
  quantized::FixedMultiplier f;
  if (!quantized::multiplier_of_product_ratio(a_bits, b_bits, c_bits, &f)) [[unlikely]] return false;
  return quantise(f, reduced, bits, out);
}

bool average_pool_scale(Product product, uint32_t ifm_bits, uint32_t ofm_bits, uint32_t kernel_elements, ScalePair* out) {
  quantized::Scale a, b;
  if (kernel_elements == 0 || !quantized::split_scale(ifm_bits, &a) || !quantized::split_scale(ofm_bits, &b)) [[unlikely]] return false;
  // r = ifm / ofm = (a.mantissa / b.mantissa) * 2^d, both mantissas in [2^23, 2^24).
  const int64_t d64 = int64_t{a.exponent} - b.exponent;
  if (d64 > 40 || d64 < -40) [[unlikely]] return false;   // |log2 r| > 40: no 32-bit multiplier can hold the result
  const int32_t d = static_cast<int32_t>(d64);
  // Step 1. r > 1 exactly when d > 0, or d == 0 and the IFM mantissa is larger (both mantissas have their top bit at 2^23).
  int32_t rescale_bits = 0;
  if (d > 0 || (d == 0 && a.mantissa > b.mantissa)) {
    uint64_t ceil_r = 0;
    if (!ceil_scaled(a.mantissa, 1, d, b.mantissa, &ceil_r)) [[unlikely]] return false;
    rescale_bits = log2_floor(ceil_r) + 2;
  } else if (d < 0 || a.mantissa < b.mantissa) {
    uint64_t ceil_inverse = 0;
    if (!ceil_scaled(b.mantissa, 1, -d, a.mantissa, &ceil_inverse)) [[unlikely]] return false;
    rescale_bits = -log2_floor(ceil_inverse);
  }
  // Step 2: frexp's exponent of k - 1 (0 for k = 1): x = m * 2^e with 0.5 <= m < 1, so e = floor(log2 x) + 1.
  const uint32_t k_minus_1 = kernel_elements - 1;
  const int32_t exp = k_minus_1 == 0 ? 0 : log2_floor(k_minus_1) + 1;
  // Step 3.
  const int32_t n = static_cast<int32_t>(multiplier_bits(product)) - 1 - rescale_bits;
  const int32_t shift = n + exp;
  if (n < 0 || shift < 0 || shift > 62) [[unlikely]] return false;
  // Step 4: multiplier = ceil(r * floor((2^(n+exp) + 2^exp) / k)).
  const uint64_t numerator = (uint64_t{1} << shift) + (uint64_t{1} << exp);
  const uint64_t factor = numerator / kernel_elements;
  uint64_t multiplier = 0;
  if (!ceil_scaled(a.mantissa, factor, d, b.mantissa, &multiplier)) [[unlikely]] return false;
  if (multiplier == 0 || multiplier >= (uint64_t{1} << multiplier_bits(product))) [[unlikely]] return false;
  out->multiplier = static_cast<uint32_t>(multiplier);
  out->shift = static_cast<uint8_t>(shift);
  return true;
}

bool copy_scale(Product product, uint32_t ifm_bits, uint32_t ofm_bits, ScalePair* out) {
  ScalePair q;
  if (!quantise_ratio(ifm_bits, ofm_bits, false, multiplier_bits(product), &q)) [[unlikely]] return false;
  // Exactly 1.0: a power-of-two multiplier equal to 2^shift.
  const bool one = q.shift < 32 && q.multiplier == (uint32_t{1} << q.shift);
  if (product != Product::U85 && one) return average_pool_scale(product, ifm_bits, ofm_bits, 1, out);
  *out = q;
  return true;
}

bool add_scales(Product product, uint32_t a_bits, uint32_t b_bits, uint32_t out_bits, AddScales* out) {
  quantized::Scale sa, sb, so;
  if (!quantized::split_scale(a_bits, &sa) || !quantized::split_scale(b_bits, &sb) || !quantized::split_scale(out_bits, &so)) [[unlikely]] return false;
  *out = AddScales{};
  const uint32_t bits = multiplier_bits(product);
  if (a_bits == b_bits && b_bits == out_bits) {
    out->identity = true;
    out->opa = out->opb = out->ofm = ScalePair{1, 0};
    // U85: dbl_rnd 20 for 8-bit operands. U55/U65: scale_mode 0, a 16-bit multiplier of 1 on each operand and no input shift.
    if (product == Product::U85) out->opa_dbl_rnd = out->opb_dbl_rnd = kElementwiseInputShift;
    return true;
  }
  // max and min of the two input scales; a scale compares as its bit pattern (positive singles order like their bits).
  const bool a_smaller = a_bits < b_bits;
  const uint32_t max_bits = a_smaller ? b_bits : a_bits;
  const uint32_t min_bits = a_smaller ? a_bits : b_bits;
  quantized::FixedMultiplier f;
  // OFM = quantise(2 max / (ofm * 2^20)) = (max / ofm) * 2^-19 on both devices.
  if (!quantized::multiplier_of_ratio(max_bits, out_bits, &f)) [[unlikely]] return false;
  f.shift += static_cast<int32_t>(kElementwiseInputShift - 1);
  if (!quantise(f, false, bits, &out->ofm)) [[unlikely]] return false;
  if (product == Product::U85) {
    // Simplified mode: each input to s * 2^20 / (2 max) = (s / max) * 2^19.
    if (!quantized::multiplier_of_ratio(a_bits, max_bits, &f)) [[unlikely]] return false;
    f.shift -= static_cast<int32_t>(kElementwiseInputShift - 1);
    if (!quantise(f, false, bits, &out->opa)) [[unlikely]] return false;
    if (!quantized::multiplier_of_ratio(b_bits, max_bits, &f)) [[unlikely]] return false;
    f.shift -= static_cast<int32_t>(kElementwiseInputShift - 1);
    if (!quantise(f, false, bits, &out->opb)) [[unlikely]] return false;
    out->opa_dbl_rnd = out->opb_dbl_rnd = kElementwiseInputShift;
    return true;
  }
  // Advanced mode: the operand with the smaller scale is rescaled by min * 2^20 / (2 max) through OPA; OPB is 0.
  if (!quantized::multiplier_of_ratio(min_bits, max_bits, &f)) [[unlikely]] return false;
  f.shift -= static_cast<int32_t>(kElementwiseInputShift - 1);
  if (!quantise(f, false, bits, &out->opa)) [[unlikely]] return false;
  out->opb = ScalePair{0, 0};
  out->scale_mode = a_smaller ? 1 : 2;
  return true;
}

bool mul_scale(Product product, uint32_t a_bits, uint32_t b_bits, uint32_t out_bits, ScalePair* out) {
  return quantise_product_ratio(a_bits, b_bits, out_bits, false, multiplier_bits(product), out);
}

bool u65_round_code(RoundMode mode, uint8_t* code) {
  switch (mode) {
    case RoundMode::DoubleSymmetric: *code = 0; return true;
    case RoundMode::TruncateTowardsZero: *code = 1; return true;
    case RoundMode::Natural: *code = 2; return true;
    default: return false;
  }
}

bool u65_round_mode(uint8_t code, RoundMode* mode) {
  static constexpr RoundMode kModes[3] = {RoundMode::DoubleSymmetric, RoundMode::TruncateTowardsZero, RoundMode::Natural};
  if (code >= 3) [[unlikely]] return false;
  *mode = kModes[code];
  return true;
}

bool u85_round_mode(uint8_t code, RoundMode* mode) {
  if (code > 5) [[unlikely]] return false;
  *mode = static_cast<RoundMode>(code);
  return true;
}

int64_t scale_and_round(int64_t x, uint32_t multiplier, uint32_t shift, RoundMode mode, uint32_t dbl_rnd) {
  const __int128 v = static_cast<__int128>(x) * multiplier;
  if (shift == 0) {
    const __int128 most = INT64_MAX, least = INT64_MIN;
    return static_cast<int64_t>(v > most ? most : v < least ? least : v);
  }
  if (shift > 126) shift = 126;
  const __int128 r = static_cast<__int128>(1) << (shift - 1);
  __int128 d = 0;
  if (dbl_rnd <= 30 && shift > 31 - dbl_rnd) d = static_cast<__int128>(1) << (30 - dbl_rnd);
  const bool negative = v < 0;
  __int128 a = 0;
  switch (mode) {
    case RoundMode::Natural: a = r; break;
    case RoundMode::Symmetric: a = negative ? r - 1 : r; break;
    case RoundMode::TruncateTowardsZero: a = negative ? (static_cast<__int128>(1) << shift) - 1 : 0; break;
    case RoundMode::TruncateTowardsMinusInfinity: a = 0; break;
    case RoundMode::DoubleSymmetric: a = negative ? r - d : r + d; break;
    case RoundMode::DoubleAsymmetric: a = r + d; break;
  }
  const __int128 result = (v + a) >> shift;
  const __int128 most = INT64_MAX, least = INT64_MIN;
  return static_cast<int64_t>(result > most ? most : result < least ? least : result);
}

}  // namespace hardware::ethos_u
