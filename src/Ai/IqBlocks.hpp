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

// The blocks of the IQ1, IQ2 and IQ3 weight types. They spend about one to three bits on a weight by storing 8 (IQ3: 4) weights at once as the number of a pattern
// in a table of good ones. A block of 256 weights holds the numbers of its patterns, the signs the patterns lack, and a scale for each 16 (or 32) weights:
//     weight = step * scale,   the steps of a pattern with their signs: 8, 25, 43 (IQ2), 4 .. 62 (IQ3_XXS), 1, 3 .. 15 (IQ3_S)
// IQ1's patterns have signs of their own (-1, 0, 1) and instead a small shift for all weights of a pattern: steps of 8 * (-1, 0, 1) + 1 or - 1, of an eighth of the scale.
//
// The tables themselves (IqTables.inc) are in no description of the format. They were measured: see tests/AiMeasureIq.cpp.
#pragma once
#include "Ai/TensorType.hpp"

namespace ai {

enum class IqTable : uint8_t { Iq1, Iq2Xxs, Iq2Xs, Iq2S, Iq3Xxs, Iq3S };
constexpr uint32_t kIqTables = 6;

struct IqTableInfo {
  const char* name;
  uint32_t entries, width;      // patterns, and the weights in each
  uint32_t step_bits;           // a pattern in the table is the numbers of its steps, of so many bits each, the first in the lowest
  int8_t steps[8];
};
inline constexpr IqTableInfo kIqTableInfo[kIqTables] = {
    {"Iq1", 2048, 8, 2, {-8, 0, 8}},   {"Iq2Xxs", 256, 8, 2, {8, 25, 43}},   {"Iq2Xs", 512, 8, 2, {8, 25, 43}},
    {"Iq2S", 1024, 8, 2, {8, 25, 43}}, {"Iq3Xxs", 256, 4, 3, {4, 12, 20, 28, 36, 44, 52, 62}}, {"Iq3S", 512, 4, 3, {1, 3, 5, 7, 9, 11, 13, 15}},
};

// A block taken apart, but for looking up its patterns.
struct IqBlock {
  IqTable table = IqTable::Iq1;
  uint16_t pattern[64];      // (32 of 8 weights, or 64 of 4)
  uint8_t minus[64];         // bit i: the pattern's weight i is negative
  int8_t shift[64];          // what is added to each step
  float scale[16];           // for each 16 weights
};
constexpr bool is_iq_type(TensorType type) {
  const uint32_t t = static_cast<uint32_t>(type);
  return (t < 32) & ((uint32_t{1} << 16 | 1u << 17 | 1u << 18 | 1u << 19 | 1u << 21 | 1u << 22 | 1u << 29) >> (t & 31));
}
// `b` is one block of an IQ type.
void take_iq_block(TensorType type, ConstByteView b, IqBlock* out);

// All the tables one after the other, each weight of a pattern as its step (what a GPU looks them up in); and where a table starts there.
constexpr uint32_t iq_table_offset(IqTable table) {
  uint32_t at = 0;
  for (uint32_t t = 0; t < static_cast<uint32_t>(table); ++t) at += kIqTableInfo[t].entries * kIqTableInfo[t].width;
  return at;
}
constexpr uint32_t kIqStepBytes = iq_table_offset(static_cast<IqTable>(kIqTables));
ConstByteView iq_steps();

// One block's weights.
void unpack_iq_block(TensorType type, ConstByteView b, UnpackedWeights* out);

}  // namespace ai
