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

#include "Font/Variations.hpp"

namespace font {

using namespace ot;

namespace {

constexpr int32_t kOne = 1 << 14;

int32_t round_to_int(double v) { return static_cast<int32_t>(v + (v < 0 ? -0.5 : 0.5)); }

// How much one axis counts for a region that starts, has its full effect and ends at these coordinates (OpenType, "Algorithm for interpolation of instance values").
float axis_scalar(int32_t start, int32_t peak, int32_t end, int32_t at) {
  if (peak == 0 || at == peak || start > peak || peak > end || (start < 0 && end > 0)) return 1;
  if (at <= start || at >= end) return 0;
  return at < peak ? static_cast<float>(at - start) / static_cast<float>(peak - start) : static_cast<float>(end - at) / static_cast<float>(end - peak);
}

int32_t coordinate(Coordinates at, uint64_t axis) { return axis < at.size() ? at[axis] : 0; }

}  // namespace

float ItemVariationStore::scalar(uint32_t outer, uint32_t index, Coordinates at) const {
  const uint32_t region = u16_at(data(outer), 6 + uint64_t{index} * 2);
  const ConstByteView regions = table32_at(table_, 2);
  const uint32_t axes = count_at(regions, 0);
  if (region >= count_at(regions, 2)) [[unlikely]] return 0;
  float scalar = 1;
  for (uint32_t i = 0; i < axes && scalar != 0; ++i) {
    const uint64_t entry = 4 + (uint64_t{region} * axes + i) * 6;
    if (u16_at(regions, entry + 4) == kMissing) [[unlikely]] return 0;
    scalar *= axis_scalar(s16_at(regions, entry), s16_at(regions, entry + 2), s16_at(regions, entry + 4), coordinate(at, i));
  }
  return scalar;
}

float ItemVariationStore::delta(uint32_t outer, uint32_t inner, Coordinates at) const {
  const ConstByteView d = data(outer);
  if (inner >= count_at(d, 0)) return 0;
  const uint32_t words = count_at(d, 2), wide = words & 0x7FFF, regions = count_at(d, 4);
  if (wide > regions) [[unlikely]] return 0;
  const uint64_t narrow_size = words & 0x8000 ? 2 : 1, wide_size = narrow_size * 2;
  const uint64_t row = 6 + uint64_t{regions} * 2 + inner * (wide * wide_size + (regions - wide) * narrow_size);
  float sum = 0;
  for (uint32_t i = 0; i < regions; ++i) {
    const bool is_wide = i < wide;
    const uint64_t where = row + (is_wide ? i * wide_size : wide * wide_size + (i - wide) * narrow_size);
    const uint64_t size = is_wide ? wide_size : narrow_size;
    int32_t value;
    if (size == 4) value = u32_at(d, where) == kMissing && where + 4 > d.size() ? 0 : static_cast<int32_t>(u32_at(d, where));
    else if (size == 2) value = s16_at(d, where);
    else value = where < d.size() ? static_cast<int8_t>(d[where]) : 0;
    if (value != 0) sum += static_cast<float>(value) * scalar(outer, i, at);
  }
  return sum;
}

uint32_t map_delta_set(ConstByteView map, uint32_t item) {
  if (map.empty()) return item;
  const uint32_t format = map[0], entry = u8_at(map, 1), count = format == 0 ? count_at(map, 2) : u32_at(map, 2);
  if (format > 1 || entry == kMissing || count == 0 || count == kMissing) return item;
  const uint32_t index = item < count ? item : count - 1, size = ((entry >> 4) & 3) + 1, inner_bits = (entry & 15) + 1;
  uint32_t value = 0;
  for (uint32_t i = 0; i < size; ++i) {
    const uint32_t byte = u8_at(map, (format == 0 ? 4 : 6) + uint64_t{index} * size + i);
    if (byte == kMissing) [[unlikely]] return kMissing;
    value = value << 8 | byte;
  }
  return (value >> inner_bits) << 16 | (value & ((1u << inner_bits) - 1));
}

bool read_axes(ConstByteView fvar, List<FontAxis>* axes) {
  axes->clear();
  if (u16_at(fvar, 0) != 1) return true;
  const uint32_t first = u16_at(fvar, 4), count = count_at(fvar, 8), size = u16_at(fvar, 10);
  if (first == kMissing || size == kMissing || size < 20 || count > kMaxFontAxes) return true;
  for (uint32_t i = 0; i < count; ++i) {
    const ConstByteView record = table_from(fvar, first + i * size);
    if (record.size() < 20) [[unlikely]] {   // (a font that is cut off here has no axes at all: the coordinates would not be the ones its tables mean)
      axes->clear();
      return true;
    }
    const auto fixed = [&](uint64_t at) { return static_cast<float>(static_cast<int32_t>(u32_at(record, at))) / 65536.0f; };
    FontAxis axis{u32_at(record, 0), fixed(4), fixed(8), fixed(12)};
    axis.min = axis.min < axis.normal ? axis.min : axis.normal;
    axis.max = axis.max > axis.normal ? axis.max : axis.normal;
    if (!axes->push_back(axis)) [[unlikely]] return false;
  }
  return true;
}

bool place_of(ArrayView<const FontAxis> axes, ConstByteView avar, ArrayView<const FontVariation> settings, allocators::IAllocator& allocator, List<int16_t>* at) {
  at->clear();
  for (const FontAxis& axis : axes) {
    float value = axis.normal;
    for (const FontVariation& s : settings)
      if (s.tag == axis.tag) value = s.value;
    value = value < axis.min ? axis.min : value > axis.max ? axis.max : value;
    float way = 0;
    if (value < axis.normal) way = (value - axis.normal) / (axis.normal - axis.min);
    else if (value > axis.normal) way = (value - axis.normal) / (axis.max - axis.normal);
    if (!at->push_back(static_cast<int16_t>(round_to_int(static_cast<double>(way) * kOne)))) [[unlikely]] return false;
  }
  const uint32_t version = u16_at(avar, 0);
  if (version != 1 && version != 2) return true;
  // Each axis is bent by line segments between pairs of coordinates.
  uint64_t map = 8;
  const uint32_t maps = count_at(avar, 6);
  for (uint32_t i = 0; i < maps; ++i) {
    const uint32_t pairs = u16_at(avar, map);
    if (pairs == kMissing) break;
    const uint64_t first = map + 2;
    map = first + uint64_t{pairs} * 4;
    if (i >= at->count() || pairs == 0 || map > avar.size()) continue;
    const auto from = [&](uint32_t k) { return s16_at(avar, first + uint64_t{k} * 4); };
    const auto to = [&](uint32_t k) { return s16_at(avar, first + uint64_t{k} * 4 + 2); };
    const int32_t v = (*at)[i];
    int32_t bent;
    uint32_t k = 0;
    while (k < pairs && from(k) < v) ++k;
    if (k == pairs) bent = v - from(pairs - 1) + to(pairs - 1);
    else if (k == 0 || from(k) == v) bent = v - from(k) + to(k);
    else bent = round_to_int(to(k - 1) + static_cast<double>(to(k) - to(k - 1)) * (v - from(k - 1)) / (from(k) - from(k - 1)));
    (*at)[i] = static_cast<int16_t>(bent < -kOne ? -kOne : bent > kOne ? kOne : bent);
  }
  if (version == 1) return true;
  // Version 2: what each coordinate becomes depends on the others too.
  const ConstByteView index = table32_at(avar, map);
  const ItemVariationStore store(table32_at(avar, map + 4));
  if (store.empty()) return true;
  List<int16_t> bent(allocator);
  if (!bent.append(static_cast<const List<int16_t>&>(*at).view())) [[unlikely]] return false;
  const Coordinates before = static_cast<const List<int16_t>&>(bent).view();
  for (uint32_t i = 0; i < at->count(); ++i) {
    const uint32_t item = map_delta_set(index, i);
    const int32_t v = before[i] + (item == kMissing ? 0 : round_to_int(static_cast<double>(store.delta(item >> 16, item & 0xFFFF, before))));
    (*at)[i] = static_cast<int16_t>(v < -kOne ? -kOne : v > kOne ? kOne : v);
  }
  return true;
}

// ---- gvar -----------------------------------------------------------------------------------------------------------------------

namespace {

// A list of point numbers, packed; `all` if it stands for every point. False if it is damaged or memory ran out (then `*memory` is false).
bool read_points(ConstByteView v, uint64_t* at, List<uint16_t>* points, bool* all, bool* memory) {
  points->clear();
  uint32_t count = u8_at(v, (*at)++);
  if (count == kMissing) return false;
  *all = count == 0;
  if (count & 0x80) {
    const uint32_t low = u8_at(v, (*at)++);
    if (low == kMissing) return false;
    count = (count & 0x7F) << 8 | low;
  }
  uint32_t point = 0;
  while (points->count() < count) {
    const uint32_t control = u8_at(v, (*at)++);
    if (control == kMissing) return false;
    for (uint32_t run = (control & 0x7F) + 1; run != 0; --run) {
      if (points->count() >= count) return false;
      uint32_t step;
      if (control & 0x80) step = u16_at(v, *at), *at += 2;
      else step = u8_at(v, (*at)++);
      if (step == kMissing) return false;
      point += step;
      if (!points->push_back(static_cast<uint16_t>(point))) [[unlikely]] return *memory = false;
    }
  }
  return true;
}

bool read_deltas(ConstByteView v, uint64_t* at, uint64_t count, List<int32_t>* deltas, bool* memory) {
  deltas->clear();
  if (!deltas->reserve(count)) [[unlikely]] return *memory = false;
  while (deltas->count() < count) {
    const uint32_t control = u8_at(v, (*at)++);
    if (control == kMissing) return false;
    const uint32_t size = (control >> 6) == 0 ? 1 : (control >> 6) == 1 ? 2 : (control >> 6) == 2 ? 0 : 4;
    const uint32_t run = (control & 0x3F) + 1;
    if (run > count - deltas->count() || (size != 0 && (*at > v.size() || v.size() - *at < uint64_t{run} * size))) return false;
    for (uint32_t i = 0; i < run; ++i) {
      int32_t d = 0;
      if (size == 1) d = static_cast<int8_t>(v[*at]);
      else if (size == 2) d = s16_at(v, *at);
      else if (size == 4) d = static_cast<int32_t>(u32_at(v, *at));
      *at += size;
      if (!deltas->push_back(d)) [[unlikely]] return *memory = false;
    }
  }
  return true;
}

// What a point nothing is said about moves by, between two of its contour that are: like the nearer one outside of them, in proportion between them.
float between(int32_t at, int32_t a, float da, int32_t b, float db) {
  if (a == b) return da == db ? da : 0;
  if (a > b) {
    const int32_t t = a;
    a = b, b = t;
    const float d = da;
    da = db, db = d;
  }
  if (at <= a) return da;
  if (at >= b) return db;
  return da + (db - da) * static_cast<float>(at - a) / static_cast<float>(b - a);
}

}  // namespace

bool GlyphVariations::deltas(uint32_t glyph, ArrayView<const Point> points, ArrayView<const uint32_t> contour_ends, Coordinates at, allocators::IAllocator& allocator,
                             List<PointDelta>* out) const {
  const uint64_t all_points = points.size() + 4;
  out->clear();
  if (!out->resize(all_points)) [[unlikely]] return false;
  for (PointDelta& d : out->view()) d = PointDelta();
  const uint32_t axes = count_at(gvar_, 4), shared_count = count_at(gvar_, 6);
  const ConstByteView shared_tuples = table32_at(gvar_, 8), data = table32_at(gvar_, 16);
  if (glyph >= count_at(gvar_, 12) || axes == 0) return true;
  const bool wide = (count_at(gvar_, 14) & 1) != 0;
  const uint64_t start = wide ? u32_at(gvar_, 20 + uint64_t{glyph} * 4) : uint64_t{u16_at(gvar_, 20 + uint64_t{glyph} * 2)} * 2;
  const uint64_t end = wide ? u32_at(gvar_, 24 + uint64_t{glyph} * 4) : uint64_t{u16_at(gvar_, 22 + uint64_t{glyph} * 2)} * 2;
  ConstByteView v;
  if (end <= start || !data.try_subview(start, end - start, &v)) return true;

  const uint32_t tuples = count_at(v, 0);
  uint64_t serialized = u16_at(v, 2);
  bool memory = true, shared_all = true;
  List<uint16_t> shared_points(allocator), own_points(allocator);
  List<int32_t> xs(allocator), ys(allocator);
  List<PointDelta> moved(allocator);
  List<uint8_t> said(allocator);
  if ((tuples & 0x8000) && !read_points(v, &serialized, &shared_points, &shared_all, &memory)) return memory;
  uint64_t header = 4;
  for (uint32_t t = 0; t < (tuples & 0x0FFF); ++t) {
    const uint32_t size = u16_at(v, header), index = u16_at(v, header + 2);
    if (size == kMissing || index == kMissing) break;
    header += 4;
    ConstByteView peak;
    if (index & 0x8000) {
      peak = header < v.size() ? v.dropped(header) : ConstByteView();
      header += uint64_t{axes} * 2;
    } else if ((index & 0x0FFF) < shared_count) {
      const uint64_t where = uint64_t{index & 0x0FFF} * axes * 2;
      peak = where < shared_tuples.size() ? shared_tuples.dropped(where) : ConstByteView();
    }
    const bool intermediate = (index & 0x4000) != 0;
    const uint64_t ends = header;
    if (intermediate) header += uint64_t{axes} * 4;
    const uint64_t body = serialized;
    serialized += size;
    if (peak.size() < uint64_t{axes} * 2 || header > v.size()) [[unlikely]] continue;
    float scalar = 1;
    for (uint32_t a = 0; a < axes && scalar != 0; ++a) {
      const int32_t p = s16_at(peak, uint64_t{a} * 2), c = coordinate(at, a);
      const int32_t from = intermediate ? s16_at(v, ends + uint64_t{a} * 2) : p < 0 ? p : 0, to = intermediate ? s16_at(v, ends + (uint64_t{axes} + a) * 2) : p > 0 ? p : 0;
      // (without ends of its own, a region goes from the middle to its peak, which is also where it ends)
      scalar *= intermediate ? axis_scalar(from, p, to, c) : p == 0 || c == p ? 1.0f : c == 0 || c < from || c > to ? 0.0f : static_cast<float>(c) / static_cast<float>(p);
    }
    if (scalar == 0) continue;
    ConstByteView own;
    if (!v.try_subview(body, size, &own)) [[unlikely]] continue;
    uint64_t pos = 0;
    bool all = shared_all;
    const bool is_private = (index & 0x2000) != 0;
    if (is_private && !read_points(own, &pos, &own_points, &all, &memory)) {
      if (!memory) [[unlikely]] return false;
      continue;
    }
    const List<uint16_t>& numbers = is_private ? own_points : shared_points;
    const uint64_t count = all ? all_points : numbers.count();
    if (!read_deltas(own, &pos, count, &xs, &memory) || !read_deltas(own, &pos, count, &ys, &memory)) {
      if (!memory) [[unlikely]] return false;
      continue;
    }
    if (all) {
      for (uint64_t i = 0; i < all_points; ++i) {
        (*out)[i].x += static_cast<float>(xs[i]) * scalar;
        (*out)[i].y += static_cast<float>(ys[i]) * scalar;
      }
      continue;
    }
    moved.clear();
    said.clear();
    if (!moved.resize(all_points) || !said.resize(all_points)) [[unlikely]] return false;
    moved.view().fill(PointDelta());
    said.view().fill(0);
    for (uint64_t i = 0; i < count; ++i) {
      const uint32_t point = numbers[i];
      if (point >= all_points) continue;
      moved[point].x += static_cast<float>(xs[i]) * scalar;
      moved[point].y += static_cast<float>(ys[i]) * scalar;
      said[point] = 1;
    }
    uint64_t first = 0;
    for (const uint32_t last : contour_ends) {
      if (last >= points.size() || last < first) break;
      const uint64_t length = last - first + 1;
      uint64_t known = 0;   // the first point of the contour something is said about
      while (known < length && !said[first + known]) ++known;
      if (known < length) {
        uint64_t from = known;
        do {   // from one such point to the next, around
          uint64_t to = (from + 1) % length;
          while (!said[first + to]) to = (to + 1) % length;
          const Point &a = points[first + from], &b = points[first + to];
          const PointDelta da = moved[first + from], db = moved[first + to];
          for (uint64_t k = (from + 1) % length; k != to; k = (k + 1) % length) {
            const Point& p = points[first + k];
            moved[first + k] = {between(p.x, a.x, da.x, b.x, db.x), between(p.y, a.y, da.y, b.y, db.y)};
          }
          from = to;
        } while (from != known);
      }
      first = uint64_t{last} + 1;
    }
    for (uint64_t i = 0; i < all_points; ++i) {
      (*out)[i].x += moved[i].x;
      (*out)[i].y += moved[i].y;
    }
  }
  return true;
}

}  // namespace font
