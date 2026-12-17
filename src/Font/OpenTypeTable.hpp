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

// Reading the tables of an OpenType font: big-endian numbers, offsets to further tables, and the two tables that sort glyphs (coverage and class definition).
// Everything is bounds-checked: what lies past the end is kMissing, or an empty table, whose numbers are all kMissing in turn.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace font {
namespace ot {

constexpr uint32_t kMissing = 0xFFFFFFFFu;

constexpr uint32_t tag(char a, char b, char c, char d) {
  return (uint32_t{static_cast<uint8_t>(a)} << 24) | (uint32_t{static_cast<uint8_t>(b)} << 16) | (uint32_t{static_cast<uint8_t>(c)} << 8) | static_cast<uint8_t>(d);
}

inline uint32_t u16_at(ConstByteView v, uint64_t at) {
  if (v.size() < 2 || at > v.size() - 2) [[unlikely]] return kMissing;
  return (uint32_t{v[at]} << 8) | v[at + 1];
}
inline uint32_t u32_at(ConstByteView v, uint64_t at) {
  if (v.size() < 4 || at > v.size() - 4) [[unlikely]] return kMissing;
  return (uint32_t{v[at]} << 24) | (uint32_t{v[at + 1]} << 16) | (uint32_t{v[at + 2]} << 8) | v[at + 3];
}
inline uint32_t u8_at(ConstByteView v, uint64_t at) { return at < v.size() ? v[at] : kMissing; }
// A signed number; 0 past the end (where a number that is not there changes nothing).
inline int32_t s16_at(ConstByteView v, uint64_t at) {
  const uint32_t value = u16_at(v, at);
  return value == kMissing ? 0 : static_cast<int16_t>(value);
}
// How many things follow: 0 past the end.
inline uint32_t count_at(ConstByteView v, uint64_t at) {
  const uint32_t value = u16_at(v, at);
  return value == kMissing ? 0 : value;
}

inline ConstByteView table_from(ConstByteView v, uint32_t offset) { return offset == 0 || offset >= v.size() ? ConstByteView() : v.dropped(offset); }
// The table the offset at `at` (16 or 32 bits) leads to; empty if there is none.
inline ConstByteView table_at(ConstByteView v, uint64_t at) { return table_from(v, u16_at(v, at)); }
inline ConstByteView table32_at(ConstByteView v, uint64_t at) { return table_from(v, u32_at(v, at)); }

// Where a glyph stands in a coverage table; kMissing if it is not in it.
inline uint32_t coverage_index(ConstByteView coverage, uint32_t glyph) {
  const uint32_t format = u16_at(coverage, 0), count = count_at(coverage, 2);
  if (format != 1 && format != 2) return kMissing;
  const uint64_t stride = format == 1 ? 2 : 6, end = format == 1 ? 0 : 2;
  uint32_t low = 0, high = count;
  while (low < high) {   // the first entry that does not end before the glyph
    const uint32_t middle = low + (high - low) / 2;
    const uint32_t last = u16_at(coverage, 4 + middle * stride + end);
    const bool before = last < glyph;   // (kMissing is behind every glyph)
    low = before ? middle + 1 : low;
    high = before ? high : middle;
  }
  if (low == count) return kMissing;
  const uint32_t first = u16_at(coverage, 4 + low * stride);
  if (format == 1) return first == glyph ? low : kMissing;
  const uint32_t start = u16_at(coverage, 4 + low * stride + 4);
  return first > glyph || start == kMissing ? kMissing : start + (glyph - first);
}

// The class a class definition table gives a glyph; 0 if it says nothing about it.
inline uint32_t class_of(ConstByteView classes, uint32_t glyph) {
  const uint32_t format = u16_at(classes, 0);
  if (format == 1) {
    const uint32_t first = u16_at(classes, 2);
    return first == kMissing || glyph < first || glyph - first >= count_at(classes, 4) ? 0 : count_at(classes, 6 + uint64_t{glyph - first} * 2);
  }
  if (format != 2) return 0;
  uint32_t low = 0, high = count_at(classes, 2);
  const uint32_t count = high;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const bool before = u16_at(classes, 4 + uint64_t{middle} * 6 + 2) < glyph;
    low = before ? middle + 1 : low;
    high = before ? high : middle;
  }
  return low == count || u16_at(classes, 4 + uint64_t{low} * 6) > glyph ? 0 : count_at(classes, 4 + uint64_t{low} * 6 + 4);
}

}  // namespace ot
}  // namespace font
