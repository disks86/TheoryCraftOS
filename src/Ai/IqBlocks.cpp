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

#include "Ai/IqBlocks.hpp"

namespace ai {

namespace {

#include "Ai/IqTables.inc"

uint32_t load16(ConstByteView b, uint64_t at) { return b[at] | static_cast<uint32_t>(b[at + 1]) << 8; }
uint32_t load32(ConstByteView b, uint64_t at) { return load16(b, at) | load16(b, at + 2) << 16; }

// Seven signs: the eighth makes the number of minus signs even.
uint8_t eight_signs(uint32_t seven) { return static_cast<uint8_t>(seven | static_cast<uint32_t>(__builtin_popcount(seven) & 1) << 7); }
float odd(uint32_t n) { return static_cast<float>(2 * n + 1); }

// The tables with every step written out.
struct Steps {
  uint8_t bytes[kIqStepBytes];
};
constexpr Steps expand() {
  Steps out{};
  const uint16_t* const patterns[kIqTables] = {kIq1Patterns, kIq2XxsPatterns, kIq2XsPatterns, kIq2SPatterns, kIq3XxsPatterns, kIq3SPatterns};
  uint32_t at = 0;
  for (uint32_t t = 0; t < kIqTables; ++t) {
    const IqTableInfo& info = kIqTableInfo[t];
    for (uint32_t e = 0; e < info.entries; ++e)
      for (uint32_t i = 0; i < info.width; ++i) out.bytes[at++] = static_cast<uint8_t>(info.steps[patterns[t][e] >> (i * info.step_bits) & ((1u << info.step_bits) - 1)]);
  }
  return out;
}
constexpr Steps kSteps = expand();

// Eight signs as bytes: -1 where the bit is set.
struct SignMask {
  int8_t lane[8];
};
struct SignMasks {
  SignMask masks[256];
};
constexpr SignMasks kMinus = [] {
  SignMasks out{};
  for (uint32_t n = 0; n < 256; ++n)
    for (uint32_t i = 0; i < 8; ++i) out.masks[n].lane[i] = static_cast<int8_t>(0 - static_cast<int32_t>(n >> i & 1));
  return out;
}();

}  // namespace

ConstByteView iq_steps() { return ConstByteView(kSteps.bytes, kIqStepBytes); }

void unpack_iq_block(TensorType type, ConstByteView b, UnpackedWeights* out) {
  IqBlock block;
  take_iq_block(type, b, &block);
  const uint32_t t = static_cast<uint32_t>(block.table), width = kIqTableInfo[t].width, count = 256 / width;
  const ConstByteView steps = iq_steps().subview(iq_table_offset(block.table), uint64_t{kIqTableInfo[t].entries} * width);
  for (uint32_t p = 0; p < count; ++p) {
    const ConstByteView pattern = steps.subview(uint64_t{block.pattern[p]} * width, width);
    const SignMask& minus = kMinus.masks[block.minus[p]];
    int8_t* q = out->q + p * width;
    for (uint32_t i = 0; i < width; ++i) q[i] = static_cast<int8_t>((static_cast<int8_t>(pattern[i]) ^ minus.lane[i]) - minus.lane[i] + block.shift[p]);
  }
  for (uint32_t g = 0; g < 16; ++g) out->scale[g] = block.scale[g], out->offset[g] = 0;
}

void take_iq_block(TensorType type, ConstByteView b, IqBlock* out) {
  const float d = half_to_float(static_cast<uint16_t>(load16(b, 0)));      // (IQ1_M's is elsewhere)
  for (uint32_t i = 0; i < 64; ++i) out->minus[i] = 0, out->shift[i] = 0;
  switch (type) {
    case TensorType::IQ2_XXS:      // scale, then for each 32 weights: four numbers of 8 bits, four times seven signs, a scale of 4 bits
      out->table = IqTable::Iq2Xxs;
      for (uint32_t g = 0; g < 8; ++g) {
        const uint32_t more = load32(b, 6 + g * 8);
        out->scale[g * 2] = out->scale[g * 2 + 1] = d * odd(more >> 28) * 0.125f;
        for (uint32_t i = 0; i < 4; ++i) out->pattern[g * 4 + i] = b[2 + g * 8 + i], out->minus[g * 4 + i] = eight_signs(more >> (7 * i) & 127);
      }
      break;
    case TensorType::IQ2_XS:      // scale, 32 times a number of 9 bits and seven signs, 16 scales of 4 bits
      out->table = IqTable::Iq2Xs;
      for (uint32_t i = 0; i < 32; ++i) {
        const uint32_t n = load16(b, 2 + i * 2);
        out->pattern[i] = static_cast<uint16_t>(n & 511), out->minus[i] = eight_signs(n >> 9);
      }
      for (uint32_t g = 0; g < 16; ++g) out->scale[g] = d * odd(b[66 + g / 2] >> (g % 2 * 4) & 15u) * 0.125f;
      break;
    case TensorType::IQ2_S:      // scale, numbers[32], signs[32], the numbers' bits 8 and 9 [8], 16 scales of 4 bits
      out->table = IqTable::Iq2S;
      for (uint32_t i = 0; i < 32; ++i) out->pattern[i] = static_cast<uint16_t>(b[2 + i] | (b[66 + i / 4] >> (i % 4 * 2) & 3u) << 8), out->minus[i] = b[34 + i];
      for (uint32_t g = 0; g < 16; ++g) out->scale[g] = d * odd(b[74 + g / 2] >> (g % 2 * 4) & 15u) * 0.125f;
      break;
    case TensorType::IQ3_XXS:      // scale, numbers[64], then for each 32 weights four times seven signs and a scale of 4 bits
      out->table = IqTable::Iq3Xxs;
      for (uint32_t i = 0; i < 64; ++i) out->pattern[i] = b[2 + i];
      for (uint32_t g = 0; g < 8; ++g) {
        const uint32_t more = load32(b, 66 + g * 4);
        out->scale[g * 2] = out->scale[g * 2 + 1] = d * odd(more >> 28) * 0.25f;
        for (uint32_t i = 0; i < 4; ++i) {
          const uint32_t signs = eight_signs(more >> (7 * i) & 127);
          out->minus[g * 8 + i * 2] = signs & 15, out->minus[g * 8 + i * 2 + 1] = static_cast<uint8_t>(signs >> 4);
        }
      }
      break;
    case TensorType::IQ3_S:      // scale, numbers[64], their bits 8 [8], signs[32], 8 scales of 4 bits
      out->table = IqTable::Iq3S;
      for (uint32_t i = 0; i < 64; ++i) {
        out->pattern[i] = static_cast<uint16_t>(b[2 + i] | (b[66 + i / 8] >> (i % 8) & 1u) << 8);
        out->minus[i] = b[74 + i / 2] >> (i % 2 * 4) & 15;
      }
      for (uint32_t g = 0; g < 16; ++g) out->scale[g] = d * odd(b[106 + g / 4] >> (g / 2 % 2 * 4) & 15u);
      break;
    case TensorType::IQ1_S:      // scale, numbers[32], then for each 32 weights 16 bits: the numbers' bits 8 .. 10, a scale of 3 bits, the shift's sign
      out->table = IqTable::Iq1;
      for (uint32_t g = 0; g < 8; ++g) {
        const uint32_t more = load16(b, 34 + g * 2);
        out->scale[g * 2] = out->scale[g * 2 + 1] = d * odd(more >> 12 & 7) * 0.125f;
        for (uint32_t i = 0; i < 4; ++i) {
          out->pattern[g * 4 + i] = static_cast<uint16_t>(b[2 + g * 4 + i] | (more >> (3 * i) & 7) << 8);
          out->shift[g * 4 + i] = more >> 15 ? -1 : 1;
        }
      }
      break;
    default: {      // IQ1_M: numbers[32], for each two a byte: twice (bits 8 .. 10, the shift's sign); four times 16 bits: four scales of 3 bits, 4 bits of the block's scale
      out->table = IqTable::Iq1;
      uint32_t whole = 0;
      for (uint32_t i = 0; i < 4; ++i) whole |= load16(b, 48 + i * 2) >> 12 << (4 * i);
      const float scale = half_to_float(static_cast<uint16_t>(whole)) * 0.125f;
      for (uint32_t g = 0; g < 16; ++g) out->scale[g] = scale * odd(load16(b, 48 + g / 4 * 2) >> (g % 4 * 3) & 7);
      for (uint32_t i = 0; i < 32; ++i) {
        const uint32_t more = b[32 + i / 2] >> (i % 2 * 4);
        out->pattern[i] = static_cast<uint16_t>(b[i] | (more & 7) << 8), out->shift[i] = more & 8 ? -1 : 1;
      }
      break;
    }
  }
}

}  // namespace ai
