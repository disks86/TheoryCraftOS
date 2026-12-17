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

#include "Font/JoiningForms.hpp"
#include "Utility/ByteStream.hpp"

namespace font {

namespace {

constexpr uint32_t kMissing = 0xFFFFFFFFu;

constexpr uint32_t tag(char a, char b, char c, char d) {
  return (uint32_t{static_cast<uint8_t>(a)} << 24) | (uint32_t{static_cast<uint8_t>(b)} << 16) | (uint32_t{static_cast<uint8_t>(c)} << 8) | static_cast<uint8_t>(d);
}

// What stands at an offset; kMissing past the end.
uint32_t u16_at(ConstByteView v, uint64_t at) {
  ConstByteView bytes;
  if (!v.try_subview(at, 2, &bytes)) [[unlikely]] return kMissing;
  return (uint32_t{bytes[0]} << 8) | bytes[1];
}
uint32_t u32_at(ConstByteView v, uint64_t at) {
  ConstByteView bytes;
  if (!v.try_subview(at, 4, &bytes)) [[unlikely]] return kMissing;
  return (uint32_t{bytes[0]} << 24) | (uint32_t{bytes[1]} << 16) | (uint32_t{bytes[2]} << 8) | bytes[3];
}
// The table an offset (of 16 bits) at `at` leads to; empty if there is none.
ConstByteView table_at(ConstByteView v, uint64_t at) {
  const uint32_t offset = u16_at(v, at);
  return offset == 0 || offset >= v.size() ? ConstByteView() : v.dropped(offset);
}

// Where a glyph stands in a coverage table; kMissing if it is not in it.
uint32_t coverage_index(ConstByteView coverage, uint32_t glyph) {
  const uint32_t format = u16_at(coverage, 0), count = u16_at(coverage, 2);
  if (count == kMissing || (format != 1 && format != 2)) return kMissing;
  const uint64_t stride = format == 1 ? 2 : 6;
  uint32_t low = 0, high = count;
  while (low < high) {   // the first entry that does not end before the glyph
    const uint32_t middle = low + (high - low) / 2;
    const uint32_t last = u16_at(coverage, 4 + middle * stride + (format == 1 ? 0 : 2));
    if (last == kMissing) [[unlikely]] return kMissing;
    const bool before = last < glyph;
    low = before ? middle + 1 : low;
    high = before ? high : middle;
  }
  if (low == count) return kMissing;
  const uint32_t first = u16_at(coverage, 4 + low * stride);
  if (format == 1) return first == glyph ? low : kMissing;
  const uint32_t start = u16_at(coverage, 4 + low * stride + 4);
  return first == kMissing || start == kMissing || first > glyph ? kMissing : start + (glyph - first);
}

}  // namespace

void JoiningForms::add_lookup(ConstByteView lookup, uint8_t use) {
  const uint32_t type = u16_at(lookup, 0), subtables = u16_at(lookup, 4);
  if (subtables == kMissing) [[unlikely]] return;
  for (uint32_t i = 0; i < subtables && count_ < kMaxSubtables; ++i) {
    ConstByteView data = table_at(lookup, 6 + uint64_t{i} * 2);
    if (data.empty()) [[unlikely]] continue;
    uint32_t kind = type;
    if (type == 7) {   // an extension: the real subtable is further away than 16 bits reach
      kind = u16_at(data, 2);
      const uint32_t offset = u32_at(data, 4);
      if (offset >= data.size()) [[unlikely]] continue;
      data = data.dropped(offset);
    }
    if (kind != (use == kLigatures ? 4u : 1u)) continue;
    subtables_[count_].data = data;
    subtables_[count_].use = use;
    ++count_;
  }
}

void JoiningForms::parse(ConstByteView gsub) {
  count_ = 0;
  const ConstByteView scripts = table_at(gsub, 4), features = table_at(gsub, 6), lookups = table_at(gsub, 8);
  const uint32_t script_count = u16_at(scripts, 0), feature_count = u16_at(features, 0), lookup_count = u16_at(lookups, 0);
  if (u16_at(gsub, 0) != 1 || script_count == kMissing || feature_count == kMissing || lookup_count == kMissing) return;
  ConstByteView script;
  for (uint32_t i = 0; i < script_count; ++i) {
    const uint32_t name = u32_at(scripts, 2 + uint64_t{i} * 6);
    if (name == tag('a', 'r', 'a', 'b') || (name == tag('D', 'F', 'L', 'T') && script.empty())) script = table_at(scripts, 6 + uint64_t{i} * 6);
    if (name == tag('a', 'r', 'a', 'b')) break;
  }
  const ConstByteView language = table_at(script, 0);
  const uint32_t used = u16_at(language, 4);
  if (used == kMissing) return;
  struct Use {
    uint32_t feature;
    uint8_t use;
  };
  constexpr Use kUses[] = {{tag('i', 's', 'o', 'l'), static_cast<uint8_t>(JoiningForm::Isolated)}, {tag('f', 'i', 'n', 'a'), static_cast<uint8_t>(JoiningForm::Final)},
                           {tag('i', 'n', 'i', 't'), static_cast<uint8_t>(JoiningForm::Initial)},  {tag('m', 'e', 'd', 'i'), static_cast<uint8_t>(JoiningForm::Medial)},
                           {tag('r', 'l', 'i', 'g'), kLigatures},                                  {tag('l', 'i', 'g', 'a'), kLigatures}};
  for (uint32_t i = 0; i < used; ++i) {
    const uint32_t index = u16_at(language, 6 + uint64_t{i} * 2);
    if (index >= feature_count) [[unlikely]] continue;
    const uint32_t name = u32_at(features, 2 + uint64_t{index} * 6);
    for (const Use& use : kUses) {
      if (use.feature != name) continue;
      const ConstByteView feature = table_at(features, 6 + uint64_t{index} * 6);
      const uint32_t count = u16_at(feature, 2);
      for (uint32_t k = 0; count != kMissing && k < count; ++k) {
        const uint32_t lookup = u16_at(feature, 4 + uint64_t{k} * 2);
        if (lookup < lookup_count) add_lookup(table_at(lookups, 2 + uint64_t{lookup} * 2), use.use);
      }
    }
  }
}

uint32_t JoiningForms::form(JoiningForm form, uint32_t glyph) const {
  for (const Subtable& subtable : ArrayView<const Subtable>(subtables_).first(count_)) {
    if (subtable.use != static_cast<uint8_t>(form)) continue;
    const uint32_t index = coverage_index(table_at(subtable.data, 2), glyph);
    if (index == kMissing) continue;
    const uint32_t format = u16_at(subtable.data, 0);
    if (format == 1) {
      const uint32_t delta = u16_at(subtable.data, 4);
      if (delta != kMissing) return (glyph + delta) & 0xFFFF;
    } else if (format == 2 && index < u16_at(subtable.data, 4)) {
      const uint32_t to = u16_at(subtable.data, 6 + uint64_t{index} * 2);
      if (to != kMissing) return to;
    }
  }
  return 0;
}

uint32_t JoiningForms::ligature(uint32_t first, uint32_t second) const {
  for (const Subtable& subtable : ArrayView<const Subtable>(subtables_).first(count_)) {
    if (subtable.use != kLigatures || u16_at(subtable.data, 0) != 1) continue;
    const uint32_t index = coverage_index(table_at(subtable.data, 2), first);
    const uint32_t sets = u16_at(subtable.data, 4);
    if (index == kMissing || sets == kMissing || index >= sets) continue;
    const ConstByteView set = table_at(subtable.data, 6 + uint64_t{index} * 2);
    const uint32_t count = u16_at(set, 0);
    for (uint32_t i = 0; count != kMissing && i < count; ++i) {
      const ConstByteView one = table_at(set, 2 + uint64_t{i} * 2);
      if (one.empty()) [[unlikely]] break;
      if (u16_at(one, 2) == 2 && u16_at(one, 4) == second) return u16_at(one, 0);
    }
  }
  return 0;
}

}  // namespace font
