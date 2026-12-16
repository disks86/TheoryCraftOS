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

#include "Document/Pdf/Reader/CMap.hpp"

#include "Document/Pdf/Reader/FontNames.hpp"
#include "Media/Zlib.hpp"
#include "Proofing/Sort.hpp"

namespace document::pdf {

namespace {

constexpr StringView kOrderings[4] = {"GB1", "CNS1", "Japan1", "Korea1"};
constexpr uint64_t kMaxRanges = 1u << 20, kMaxOpen = 32;

bool varint(ConstByteView* in, uint32_t* out) {
  uint32_t v = 0;
  for (uint32_t shift = 0; shift < 35 && !in->empty(); shift += 7) {
    const uint8_t b = (*in)[0];
    *in = in->dropped(1);
    v |= uint32_t{b & 0x7Fu} << (shift & 31);
    if (!(b & 0x80)) {
      *out = v;
      return true;
    }
  }
  return false;
}

uint32_t code_of(const Object& string) {
  uint32_t v = 0;
  for (const uint8_t b : string.bytes().at_most(4)) v = v << 8 | b;
  return v;
}

}  // namespace

Collection collection_named(StringView ordering) {
  for (uint32_t i = 0; i < 4; ++i)
    if (ordering.equals(kOrderings[i])) return static_cast<Collection>(i);
  return Collection::None;
}

bool CMap::unpack(const PackedCMap& map) {
  ByteBuffer raw(allocator_);
  if (!media::inflate(map.deflated, &raw, map.unpacked)) [[unlikely]] return false;
  ConstByteView in = raw.view();
  uint32_t count = 0;
  if (!varint(&in, &count)) return false;
  for (uint32_t i = 0; i < count; ++i) {
    Space s{};
    if (!varint(&in, &s.bytes) || !varint(&in, &s.low) || !varint(&in, &s.high) || !spaces_.push_back(s)) [[unlikely]] return false;
  }
  if (!varint(&in, &count) || count > kMaxRanges || !ranges_.reserve(ranges_.count() + count)) [[unlikely]] return false;
  uint32_t bytes = 0, next = 0, value = 0;
  for (uint32_t i = 0; i < count; ++i) {
    Range r{};
    uint32_t gap = 0, length = 0, step = 0;
    if (!varint(&in, &r.bytes) || !varint(&in, &gap) || !varint(&in, &length) || !varint(&in, &step)) return false;
    if (r.bytes != bytes) next = 0;
    bytes = r.bytes;
    r.low = next + gap;
    r.high = r.low + length;
    r.cid = value + (step >> 1 ^ (0 - (step & 1)));
    next = r.high + 1;
    value = r.cid + length + 1;
    if (!ranges_.push_back(r)) [[unlikely]] return false;
  }
  return true;
}

bool CMap::load_predefined(StringView name, uint32_t depth) {
  if (name.equals("Identity-H") || name.equals("Identity-V")) {
    identity_ = true;
    vertical_ = name.ends_with('V');
    return true;
  }
  for (const PackedCMap& map : packed_cmaps()) {
    if (!name.equals(map.name)) continue;
    const StringView uses(map.uses);
    if (!uses.empty() && (depth > 4 || !load_predefined(uses, depth + 1))) return false;
    const uint64_t before = ranges_.count();
    if (!unpack(map)) [[unlikely]] return false;
    collection_ = static_cast<Collection>(map.collection);
    vertical_ = map.vertical;
    unicode_ = name.contains("UCS2") || name.contains("UTF16");
    if (before != 0) sort();
    return true;
  }
  return false;
}

bool CMap::load_unicode(Collection collection) {
  if (collection == Collection::None) return false;
  for (const PackedCMap& map : packed_cmaps()) {
    const StringView name(map.name);
    if (map.collection == static_cast<uint8_t>(collection) && name.starts_with("Adobe-") && name.ends_with("-UCS2")) return unpack(map);
  }
  return false;
}

// Puts the ranges in order and makes them disjoint: where two have the same code, the one that was added last (a map that adds to another) is right.
void CMap::sort() {
  struct Keyed {
    Range range;
    uint32_t order;
  };
  List<Keyed> all(allocator_);
  if (!all.reserve(ranges_.count())) [[unlikely]] return;
  for (const Range& r : ranges_.view()) (void)all.push_back({r, static_cast<uint32_t>(all.count())});
  proofing::sort_in_place(all.view(), [](const Keyed& a, const Keyed& b) {
    if (a.range.bytes != b.range.bytes) return a.range.bytes < b.range.bytes;
    return a.range.low != b.range.low ? a.range.low < b.range.low : a.order < b.order;
  });
  // One walk over the codes: `open` holds the ranges that go on, and the last added of them is the one that counts.
  List<Range> out(allocator_);
  List<Keyed> open(allocator_);
  const auto emit = [&](const Range& r, uint32_t low, uint32_t high) {
    return out.push_back({r.bytes, low, high, r.cid + (low - r.low)});
  };
  uint64_t i = 0;
  uint32_t at = 0, bytes = 0;
  bool ok = true;
  while ((i < all.count() || open.count() != 0) && ok) {
    if (open.count() == 0) {
      bytes = all[i].range.bytes;
      at = all[i].range.low;
    }
    while (i < all.count() && all[i].range.bytes == bytes && all[i].range.low <= at) {
      if (open.count() >= kMaxOpen) (void)open.remove_at(0);   // (no real map has that many for one code; a damaged one must not take for ever)
      if (all[i].range.high >= at) ok &= open.push_back(all[i]);
      ++i;
    }
    uint64_t best = 0;
    for (uint64_t k = 1; k < open.count(); ++k)
      if (open[k].order > open[best].order) best = k;
    if (open.count() == 0) continue;
    uint32_t end = open[best].range.high;
    if (i < all.count() && all[i].range.bytes == bytes && all[i].range.low <= end) end = all[i].range.low - 1;
    ok &= emit(open[best].range, at, end);
    for (uint64_t k = open.count(); k-- > 0;)
      if (open[k].range.high <= end) (void)open.remove_at(k);
    if (end == UINT32_MAX) break;
    at = end + 1;
  }
  if (!ok) [[unlikely]] return;
  ranges_.clear();
  (void)ranges_.append(out.view());
}

bool CMap::parse(ConstByteView text) {
  Parser parser(allocator_, text);
  Object before, o;
  enum class Section : uint8_t { None, Spaces, Ranges, Characters } section = Section::None;
  Object held[2];
  uint32_t have = 0;
  while (parser.next(&o, false)) {
    if (o.is_keyword()) {
      const StringView word = o.text_view();
      if (word.equals("usecmap") && before.is_name()) {
        if (ranges_.count() == 0 && !identity_) (void)load_predefined(before.text_view());
      } else if (word.equals("def")) {
        if (held[0].is_name("WMode") && before.is_integer()) vertical_ = before.as_int() == 1;
      }
      section = word.equals("begincodespacerange") ? Section::Spaces
                : word.equals("begincidrange")     ? Section::Ranges
                : word.equals("begincidchar")      ? Section::Characters
                                                   : Section::None;
      have = 0;
      before = o;
      continue;
    }
    if (section == Section::None) {
      held[0] = before;   // (the name before a value)
      before = o;
      continue;
    }
    const uint32_t wanted = section == Section::Ranges ? 3 : 2;
    if (have + 1 < wanted) {
      held[have++] = o;
      continue;
    }
    have = 0;
    const uint32_t bytes = static_cast<uint32_t>(held[0].bytes().size());
    if (!held[0].is_string() || bytes == 0 || bytes > 4) continue;
    const uint32_t low = code_of(held[0]);
    if (section == Section::Spaces) {
      if (o.is_string() && o.bytes().size() == bytes && spaces_.count() < 4096 && !spaces_.push_back({bytes, low, code_of(o)})) [[unlikely]] return false;
      continue;
    }
    const uint32_t high = section == Section::Ranges ? code_of(held[1]) : low;
    if (!o.is_number() || high < low || ranges_.count() >= kMaxRanges) continue;
    if (!add({bytes, low, high, static_cast<uint32_t>(o.as_int())})) [[unlikely]] return false;
  }
  if (parser.failed()) [[unlikely]] return false;
  if (ranges_.count() != 0) identity_ = false;
  sort();
  return true;
}

bool CMap::next(ConstByteView* text, uint32_t* code, uint32_t* bytes) const {
  if (text->empty()) return false;
  uint32_t length = 0;
  if (spaces_.count() == 0) {
    length = 2;   // the identity maps, and what a map without code spaces can only mean
  } else {
    // The code space all of whose bytes the text has; failing that, the shortest whose first byte it has.
    uint32_t partial = 0, shortest = 4;
    for (const Space& s : spaces_.view()) {
      if (s.bytes < shortest) shortest = s.bytes;
      uint32_t matched = 0;
      for (uint32_t i = 0; i < s.bytes && i < text->size(); ++i) {
        const uint32_t shift = 8 * (s.bytes - 1 - i);
        const uint8_t b = (*text)[i];
        if (b < (s.low >> shift & 0xFF) || b > (s.high >> shift & 0xFF)) break;
        ++matched;
      }
      if (matched == s.bytes) {
        length = s.bytes;
        break;
      }
      if (matched != 0 && (partial == 0 || s.bytes < partial)) partial = s.bytes;
    }
    if (length == 0) length = partial ? partial : shortest;
  }
  if (length > text->size()) length = static_cast<uint32_t>(text->size());
  uint32_t v = 0;
  for (uint32_t i = 0; i < length; ++i) v = v << 8 | (*text)[i];
  *code = v;
  *bytes = length;
  *text = text->dropped(length);
  return true;
}

uint32_t CMap::cid(uint32_t code, uint32_t bytes) const {
  if (identity_) return code;
  uint64_t low = 0, high = ranges_.count();
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    const Range& r = ranges_[middle];
    if (r.bytes < bytes || (r.bytes == bytes && r.high < code)) low = middle + 1;
    else high = middle;
  }
  if (low >= ranges_.count()) return 0;
  const Range& r = ranges_[low];
  return r.bytes == bytes && code >= r.low && code <= r.high ? r.cid + (code - r.low) : 0;
}

bool TextMap::parse(ConstByteView text) {
  Parser parser(allocator_, text);
  Object o, held[2];
  bool ranges = false, characters = false;
  uint32_t have = 0;
  const auto put = [&](uint32_t low, uint32_t high, ConstByteView utf16) {
    Range r{low, high, static_cast<uint32_t>(units_.count()), 0};
    if (ranges_.count() >= kMaxRanges) return true;
    if (utf16.size() == 1) {   // (one byte, which some programs write)
      if (!units_.push_back(utf16[0])) [[unlikely]] return false;
    }
    for (uint64_t i = 0; i + 1 < utf16.size() && i < 64; i += 2)
      if (!units_.push_back(static_cast<uint16_t>(utf16[i] << 8 | utf16[i + 1]))) [[unlikely]] return false;
    r.count = static_cast<uint32_t>(units_.count()) - r.first;
    return ranges_.push_back(r);
  };
  while (parser.next(&o, false)) {
    if (o.is_keyword()) {
      characters = o.is_keyword("beginbfchar");
      ranges = o.is_keyword("beginbfrange");
      have = 0;
      continue;
    }
    if (!characters && !ranges) continue;
    if (have + 1 < (ranges ? 3u : 2u)) {
      held[have++] = o;
      continue;
    }
    have = 0;
    if (!held[0].is_string() || (ranges && !held[1].is_string())) continue;
    const uint32_t low = code_of(held[0]), high = ranges ? code_of(held[1]) : low;
    if (high < low) continue;
    if (o.is_string()) {
      if (!put(low, high, o.bytes())) [[unlikely]] return false;
    } else if (const Array* each = o.as_array()) {
      for (uint64_t i = 0; i < each->count() && i <= high - low; ++i)
        if (!put(low + static_cast<uint32_t>(i), low + static_cast<uint32_t>(i), (*each)[i].bytes())) [[unlikely]] return false;
    }
  }
  if (parser.failed()) [[unlikely]] return false;
  proofing::sort_in_place(ranges_.view(), [](const Range& a, const Range& b) { return a.low < b.low; });
  return true;
}

bool TextMap::append(uint32_t code, String* out) const {
  uint64_t low = 0, high = ranges_.count();   // the last range that starts at or before the code
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    if (ranges_[middle].low <= code) low = middle + 1;
    else high = middle;
  }
  if (low == 0 || ranges_[low - 1].high < code) return false;
  const Range& r = ranges_[low - 1];
  for (uint32_t i = 0; i < r.count; ++i) {
    uint32_t u = units_[r.first + uint64_t{i}];
    if (i + 1 == r.count) u = (u + (code - r.low)) & 0xFFFF;
    if (u >= 0xD800 && u < 0xDC00 && i + 1 < r.count) {
      uint32_t second = units_[r.first + uint64_t{i} + 1];
      if (i + 2 == r.count) second += code - r.low;
      ++i;
      u = 0x10000 + ((u - 0xD800) << 10) + ((second - 0xDC00) & 0x3FF);
    }
    if (u == 0 || (u >= 0xD800 && u < 0xE000)) continue;
    if (!append_code_point(out, u)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace document::pdf
