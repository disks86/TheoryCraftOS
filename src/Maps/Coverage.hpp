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

// How much of each pixel a set of shapes covers: the one rasterizer behind everything on the map, areas, roads and letters. All shapes of one colour are put
// in together and painted in one pass, which is what makes a tile with thousands of roads cheap. (The rasterizers of documents, Graphics/Metafile and
// Document/Xps, draw shape by shape.)
//
// Every edge adds the signed area it covers to the pixels it crosses; a running sum along each row turns that into coverage. So a hole, whose ring runs the
// other way round, takes away what its outer ring added, and shapes of the same direction may overlap.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/GraphicsTypes.hpp"
#include "ObjectContainer/List.hpp"

namespace maps {

using graphics::Vec2;

class Coverage {
 public:
  static constexpr uint32_t kMaxSide = 8192;

  explicit Coverage(allocators::IAllocator& a) : sums_(a), rows_(a) {}

  // An empty picture of that size. False if it is none or too large, or memory ran out.
  [[nodiscard]] bool resize(uint32_t width, uint32_t height);
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

  // One edge of a closed shape.
  void edge(Vec2 a, Vec2 b);
  void ring(ArrayView<const Vec2> points);      // closed from the last to the first
  // A line of that width, with round ends and corners.
  void line(ArrayView<const Vec2> points, float width);
  void dot(Vec2 center, float radius);

  // Lays the colour (0xAARRGGBB) over opaque pixels where the shapes are, and empties this. `pixels` has `pitch` pixels a row and this many rows.
  void paint(uint32_t color, ArrayView<uint32_t> pixels, uint32_t pitch);
  // The coverage (0..255) into `width() * height()` bytes, and empties this.
  void take_mask(ArrayView<uint8_t> out);

 private:
  struct Row {
    int32_t first = INT32_MAX, last = -1;      // the pixels touched
  };
  void clipped_edge(Vec2 a, Vec2 b);
  template <class F>
  void sweep(F&& pixel);      // pixel(row, x, 0..255) for those covered; empties this

  List<float> sums_;      // stride() a row: two more than there are pixels, so that an edge at the right border needs no test
  List<Row> rows_;
  uint32_t width_ = 0, height_ = 0;
  uint32_t stride() const { return width_ + 2; }
};

// `color` (its alpha scaled by `coverage` 0..255) over an opaque pixel.
inline uint32_t lay_over(uint32_t below, uint32_t color, uint32_t coverage) {
  const uint32_t a = (color >> 24) * coverage + 128, alpha = (a + (a >> 8)) >> 8, rest = 255 - alpha;
  // (two channels at a time; x * 257 >> 16 is x / 255)
  const uint32_t rb = (color & 0xFF00FF) * alpha + (below & 0xFF00FF) * rest + 0x800080;
  const uint32_t g = ((color >> 8) & 0xFF) * alpha + ((below >> 8) & 0xFF) * rest + 0x80;
  return 0xFF000000u | (((rb + ((rb >> 8) & 0xFF00FF)) >> 8) & 0xFF00FF) | (((g + (g >> 8)) >> 8) << 8);
}

}  // namespace maps
