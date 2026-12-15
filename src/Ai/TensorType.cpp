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

#include "Ai/TensorType.hpp"
#include "Ai/IqBlocks.hpp"

namespace ai {

namespace {

constexpr TensorTypeInfo kTypes[31] = {
    {"F32", 1, 4},       {"F16", 1, 2},       {"Q4_0", 32, 18},    {"Q4_1", 32, 20}, {nullptr, 0, 0}, {nullptr, 0, 0},      {"Q5_0", 32, 22}, {"Q5_1", 32, 24},
    {"Q8_0", 32, 34},    {nullptr, 0, 0},     {"Q2_K", 256, 84},   {"Q3_K", 256, 110}, {"Q4_K", 256, 144}, {"Q5_K", 256, 176}, {"Q6_K", 256, 210}, {nullptr, 0, 0},
    {"IQ2_XXS", 256, 66}, {"IQ2_XS", 256, 74}, {"IQ3_XXS", 256, 98}, {"IQ1_S", 256, 50}, {"IQ4_NL", 32, 18}, {"IQ3_S", 256, 110}, {"IQ2_S", 256, 82}, {"IQ4_XS", 256, 136},
    {nullptr, 0, 0},     {nullptr, 0, 0},     {nullptr, 0, 0},     {nullptr, 0, 0}, {nullptr, 0, 0}, {"IQ1_M", 256, 56},    {"BF16", 1, 2},
};

uint32_t load16(ConstByteView b, uint64_t at) { return b[at] | static_cast<uint32_t>(b[at + 1]) << 8; }
uint32_t load32(ConstByteView b, uint64_t at) { return load16(b, at) | load16(b, at + 2) << 16; }
float load_half(ConstByteView b, uint64_t at) { return half_to_float(static_cast<uint16_t>(load16(b, at))); }

// Gives the weights [first, first + count) one scale and offset.
void set_groups(UnpackedWeights* out, uint32_t first, uint32_t count, float scale, float offset) {
  for (uint32_t g = first / 16; g < (first + count) / 16; ++g) out->scale[g] = scale, out->offset[g] = offset;
}

// The six-bit scales and offsets of Q4_K's and Q5_K's eight groups, packed into 12 bytes: the first four have their six bits together, and the top two
// bits of these bytes are those of the last four, whose low four bits share bytes 8 .. 11.
void unpack_scales_6(ConstByteView s, uint32_t group, uint32_t* scale, uint32_t* offset) {
  const uint32_t i = group & 3;
  const bool late = group >= 4;
  *scale = late ? (s[8 + i] & 15u) | (s[i] >> 6) << 4 : s[i] & 63u;
  *offset = late ? static_cast<uint32_t>(s[8 + i] >> 4) | (s[4 + i] >> 6) << 4 : s[4 + i] & 63u;
}

// 32 weights in 16 bytes, the low halves first.
void unpack_nibbles_32(ConstByteView b, int32_t bias, int8_t* q) {
  for (uint32_t i = 0; i < 16; ++i) {
    q[i] = static_cast<int8_t>((b[i] & 15) - bias);
    q[i + 16] = static_cast<int8_t>((b[i] >> 4) - bias);
  }
}

void unpack_small_block(TensorType type, ConstByteView b, uint32_t first, UnpackedWeights* out) {
  int8_t* q = out->q + first;
  const float scale = load_half(b, 0);
  float offset = 0;
  switch (type) {
    case TensorType::Q8_0:
      for (uint32_t i = 0; i < 32; ++i) q[i] = static_cast<int8_t>(b[2 + i]);
      break;
    case TensorType::Q4_0: unpack_nibbles_32(b.subview(2, 16), 8, q); break;
    case TensorType::Q4_1:
      offset = load_half(b, 2);
      unpack_nibbles_32(b.subview(4, 16), 0, q);
      break;
    case TensorType::IQ4_NL:
      unpack_nibbles_32(b.subview(2, 16), 0, q);
      for (uint32_t i = 0; i < 32; ++i) q[i] = kIq4Steps[q[i]];
      break;
    case TensorType::Q5_0:
    case TensorType::Q5_1: {
      const bool with_offset = type == TensorType::Q5_1;
      const uint32_t at = with_offset ? 4 : 2, high = load32(b, at);
      if (with_offset) offset = load_half(b, 2);
      unpack_nibbles_32(b.subview(at + 4, 16), with_offset ? 0 : 16, q);
      for (uint32_t i = 0; i < 32; ++i) q[i] = static_cast<int8_t>(q[i] + static_cast<int32_t>((high >> i & 1) << 4));
      break;
    }
    default: break;
  }
  set_groups(out, first, 32, scale, offset);
}

void unpack_q2_k(ConstByteView b, UnpackedWeights* out) {      // scales[16], q[64], scale, offset
  const float d = load_half(b, 80), dmin = load_half(b, 82);
  for (uint32_t i = 0; i < 256; ++i) out->q[i] = static_cast<int8_t>(b[16 + (i / 128) * 32 + i % 32] >> (i % 128 / 32 * 2) & 3);
  for (uint32_t g = 0; g < 16; ++g) set_groups(out, g * 16, 16, d * static_cast<float>(b[g] & 15), -dmin * static_cast<float>(b[g] >> 4));
}

void unpack_q3_k(ConstByteView b, UnpackedWeights* out) {      // high bits[32], low bits[64], scales[12], scale
  const float d = load_half(b, 108);
  for (uint32_t i = 0; i < 256; ++i) {
    const int32_t low = b[32 + (i / 128) * 32 + i % 32] >> (i % 128 / 32 * 2) & 3, high = b[i % 32] >> (i / 32) & 1;
    out->q[i] = static_cast<int8_t>(low + high * 4 - 4);
  }
  for (uint32_t g = 0; g < 16; ++g) {
    const int32_t low = b[96 + g % 8] >> (g / 8 * 4) & 15, high = b[104 + g % 4] >> (g / 4 * 2) & 3;
    set_groups(out, g * 16, 16, d * static_cast<float>((low | high << 4) - 32), 0);
  }
}

void unpack_q45_k(ConstByteView b, bool five, UnpackedWeights* out) {      // scale, offset, scales[12], (Q5_K: high bits[32],) q[128]
  const float d = load_half(b, 0), dmin = load_half(b, 2);
  const ConstByteView scales = b.subview(4, 12), high = b.subview(16, 32), low = b.subview(five ? 48 : 16, 128);
  for (uint32_t group = 0; group < 8; ++group) {
    uint32_t scale, offset;
    unpack_scales_6(scales, group, &scale, &offset);
    set_groups(out, group * 32, 32, d * static_cast<float>(scale), -dmin * static_cast<float>(offset));
    for (uint32_t i = 0; i < 32; ++i) {
      uint32_t q = low[group / 2 * 32 + i] >> ((group & 1) * 4) & 15u;
      if (five) q |= (high[i] >> group & 1u) << 4;
      out->q[group * 32 + i] = static_cast<int8_t>(q);
    }
  }
}

void unpack_q6_k(ConstByteView b, UnpackedWeights* out) {      // low bits[128], high bits[64], scales[16], scale
  const float d = load_half(b, 208);
  for (uint32_t i = 0; i < 256; ++i) {
    const uint32_t half = i / 128, plane = i % 128 / 32, at = i % 32;
    const uint32_t low = b[half * 64 + (plane & 1) * 32 + at] >> (plane / 2 * 4) & 15u, high = b[128 + half * 32 + at] >> (plane * 2) & 3u;
    out->q[i] = static_cast<int8_t>(static_cast<int32_t>(low | high << 4) - 32);
  }
  for (uint32_t g = 0; g < 16; ++g) set_groups(out, g * 16, 16, d * static_cast<float>(static_cast<int8_t>(b[192 + g])), 0);
}

void unpack_iq4_xs(ConstByteView b, UnpackedWeights* out) {      // scale, high scale bits (16), low scale bits[4], q[128]
  const float d = load_half(b, 0);
  const uint32_t high = load16(b, 2);
  for (uint32_t group = 0; group < 8; ++group) {
    const int32_t scale = static_cast<int32_t>((b[4 + group / 2] >> ((group & 1) * 4) & 15u) | (high >> (group * 2) & 3u) << 4) - 32;
    set_groups(out, group * 32, 32, d * static_cast<float>(scale), 0);
    int8_t* q = out->q + group * 32;
    unpack_nibbles_32(b.subview(8 + group * 16, 16), 0, q);
    for (uint32_t i = 0; i < 32; ++i) q[i] = kIq4Steps[q[i]];
  }
}

}  // namespace

const TensorTypeInfo* tensor_type_info(uint32_t type) { return type < 31 && kTypes[type].name ? &kTypes[type] : nullptr; }

uint64_t tensor_row_bytes(TensorType type, uint64_t columns) {
  const TensorTypeInfo& info = tensor_type_info(type);
  const uint64_t blocks = columns / info.block_weights;
  return columns % info.block_weights == 0 && blocks <= (uint64_t{1} << 40) ? blocks * info.block_bytes : 0;
}

bool tensor_type_symmetric(TensorType type) {
  return type != TensorType::Q4_1 && type != TensorType::Q5_1 && type != TensorType::Q2_K && type != TensorType::Q4_K && type != TensorType::Q5_K;
}

uint32_t unpack_weights(TensorType type, ConstByteView blocks, UnpackedWeights* out) {
  const TensorTypeInfo& info = tensor_type_info(type);
  if (info.block_weights == 32) {
    uint32_t count = 0;
    for (; count < 256 && blocks.size() >= info.block_bytes; count += 32, blocks = blocks.dropped(info.block_bytes))
      unpack_small_block(type, blocks.first(info.block_bytes), count, out);
    return count;
  }
  if (info.block_weights != 256 || blocks.size() < info.block_bytes) [[unlikely]] return 0;
  const ConstByteView b = blocks.first(info.block_bytes);
  switch (type) {
    case TensorType::Q2_K: unpack_q2_k(b, out); break;
    case TensorType::Q3_K: unpack_q3_k(b, out); break;
    case TensorType::Q4_K: unpack_q45_k(b, false, out); break;
    case TensorType::Q5_K: unpack_q45_k(b, true, out); break;
    case TensorType::Q6_K: unpack_q6_k(b, out); break;
    case TensorType::IQ4_XS: unpack_iq4_xs(b, out); break;
    default: unpack_iq_block(type, b, out); break;
  }
  return 256;
}

float half_to_float(uint16_t half) {
  const uint32_t sign = static_cast<uint32_t>(half & 0x8000u) << 16, rest = half & 0x7FFFu;
  if (rest >= 0x7C00u) return __builtin_bit_cast(float, sign | 0x7F800000u | (rest & 0x3FFu) << 13);
  if (rest < 0x400u) {      // zero and the halves below the normal range: an exact multiple of 2^-24
    const float small = static_cast<float>(rest) * 0x1p-24f;
    return sign ? -small : small;
  }
  return __builtin_bit_cast(float, sign | ((rest << 13) + 0x38000000u));
}

uint16_t float_to_half(float value) {
  const uint32_t bits = __builtin_bit_cast(uint32_t, value), sign = bits >> 16 & 0x8000u, rest = bits & 0x7FFFFFFFu;
  if (rest > 0x7F800000u) return static_cast<uint16_t>(sign | 0x7E00u);
  if (rest >= 0x477FF000u) return static_cast<uint16_t>(sign | 0x7C00u);      // (from 65520 on it rounds to infinity)
  if (rest < 0x38800000u) {      // below 2^-14: adding 0.5 leaves the multiple of 2^-24 in the low bits, rounded by the addition itself
    const float shifted = __builtin_bit_cast(float, rest) + 0.5f;
    return static_cast<uint16_t>(sign | (__builtin_bit_cast(uint32_t, shifted) - 0x3F000000u));
  }
  const uint32_t rounded = rest - 0x38000000u + 0xFFFu + (rest >> 13 & 1);      // (a tie goes to the even one)
  return static_cast<uint16_t>(sign | rounded >> 13);
}

bool dequantize_row(TensorType type, ConstByteView row, ArrayView<float> out) {
  if (out.empty() || tensor_row_bytes(type, out.size()) != row.size()) [[unlikely]] return false;
  if (is_float_type(type)) {
    for (uint64_t i = 0; i < out.size(); ++i) {
      if (type == TensorType::F32) out[i] = __builtin_bit_cast(float, load32(row, i * 4));
      else if (type == TensorType::F16) out[i] = load_half(row, i * 2);
      else out[i] = __builtin_bit_cast(float, load16(row, i * 2) << 16);
    }
    return true;
  }
  const TensorTypeInfo& info = tensor_type_info(type);
  UnpackedWeights w;
  while (!out.empty()) {
    const uint32_t count = unpack_weights(type, row, &w);
    if (count == 0 || count > out.size()) [[unlikely]] return false;
    for (uint32_t i = 0; i < count; ++i) out[i] = static_cast<float>(w.q[i]) * w.scale[i / 16] + w.offset[i / 16];
    out = out.dropped(count);
    row = row.dropped(uint64_t{count} / info.block_weights * info.block_bytes);
  }
  return true;
}

}  // namespace ai
