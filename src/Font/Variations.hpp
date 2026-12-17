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

// Variable fonts: one file with a whole space of designs, whose axes (weight, width, slant, optical size ...) are set to a place in it. The tables that say what
// the axes are and how a setting becomes a place (fvar, avar), how numbers depend on the place (the item variation store, which HVAR, MVAR, GDEF, avar and CFF2
// share) and how the outlines of glyf do (gvar). A place is a list of coordinates, one for each axis, from -1 to 1 as 2.14 fixed point; 0 everywhere is the design the
// font shows by itself. Everything is bounds-checked: damaged data changes less, or nothing.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Font/OpenTypeTable.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace font {

// An axis set to a value of its own scale ("wght" 650), as in font-variation-settings.
struct FontVariation {
  uint32_t tag = 0;
  float value = 0;
  bool operator==(const FontVariation&) const = default;
};

struct FontAxis {
  uint32_t tag = 0;
  float min = 0, normal = 0, max = 0;
};

using Coordinates = ArrayView<const int16_t>;

// How much a region of the design space counts at a place, and the numbers that depend on regions.
class ItemVariationStore {
 public:
  ItemVariationStore() = default;
  explicit ItemVariationStore(ConstByteView table) : table_(ot::u16_at(table, 0) == 1 ? table : ConstByteView()) {}
  bool empty() const { return table_.empty(); }
  // What is added to the number [outer, inner] at that place.
  float delta(uint32_t outer, uint32_t inner, Coordinates at) const;
  uint32_t region_count(uint32_t outer) const { return ot::count_at(data(outer), 4); }
  // How much the `index`th region of the data table `outer` counts, from 0 to 1.
  float scalar(uint32_t outer, uint32_t index, Coordinates at) const;

 private:
  ConstByteView data(uint32_t outer) const { return outer < ot::count_at(table_, 6) ? ot::table32_at(table_, 8 + uint64_t{outer} * 4) : ConstByteView(); }
  ConstByteView table_;
};

// Looks up what number in a store belongs to an item (a glyph, an axis): outer << 16 | inner. Without a table they are the halves of the item's number.
uint32_t map_delta_set(ConstByteView map, uint32_t item);

// The axes of a font (at most kMaxFontAxes of them), and the place their values mean.
constexpr uint32_t kMaxFontAxes = 64;
[[nodiscard]] bool read_axes(ConstByteView fvar, List<FontAxis>* axes);
// `settings`: the later ones win; axes that are not among them keep their normal value, and the ones the font does not have mean nothing.
// `at` gets a coordinate for every axis. False if memory ran out.
[[nodiscard]] bool place_of(ArrayView<const FontAxis> axes, ConstByteView avar, ArrayView<const FontVariation> settings, allocators::IAllocator& allocator,
                            List<int16_t>* at);

// What the outline of a glyph changes by: a delta for every point (of a composite glyph: for every component), and the four points behind them that stand
// for the glyph's left edge, its right one, the top and the bottom.
struct PointDelta {
  float x = 0, y = 0;
};
class GlyphVariations {
 public:
  GlyphVariations() = default;
  explicit GlyphVariations(ConstByteView gvar) : gvar_(ot::u16_at(gvar, 0) == 1 ? gvar : ConstByteView()) {}
  bool empty() const { return gvar_.empty(); }
  struct Point {
    int32_t x, y;
  };
  // `points`: the glyph's own points, without the four; `contour_ends`: the last point of each contour (points nothing is said about move with their
  // neighbours in it), empty for a composite glyph. `deltas` gets four more than there are points. False if memory ran out.
  [[nodiscard]] bool deltas(uint32_t glyph, ArrayView<const Point> points, ArrayView<const uint32_t> contour_ends, Coordinates at, allocators::IAllocator& allocator,
                            List<PointDelta>* deltas) const;

 private:
  ConstByteView gvar_;
};

}  // namespace font
